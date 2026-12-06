/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_json_codec_selection.inc.c - Authenticate source-owned reader selection
 */
#include "xxir_json_codec_selection.h"
#include "xxir_constraint_proof_internal.h"
#include "xxir_compile_memory.h"
#include "xxir_construction.h"
#include "xxir_json_domain.h"
#include "xxir_nominal.h"
#include "xxir_prelude_source_internal.h"
#include "xxir_types.h"

static bool json_codec_text(XrXirLiteral actual, const char *expected) {
    size_t length = strlen(expected);
    return actual.bytes && actual.length == length && !memcmp(actual.bytes, expected, length);
}

static bool json_codec_enum(const XrXirTypes *types, XrXirType type, const char *name) {
    if (!xr_xir_type_is_enum(types, type) || !types->nominals->declarations) return false;
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    if (node->nominal.argument_count || node->nominal.field_count) return false;
    const XrXirNominalDeclaration *row = &types->nominals->declarations[node->nominal.declaration];
    if (!row->exported || row->parameter_count || row->field_count || row->flags ||
        !json_codec_text(row->module, xir_json_types_canonical) || !json_codec_text(row->name, name))
        return false;
    for (size_t i = 0; i < sizeof(xir_json_enums) / sizeof(*xir_json_enums); ++i) {
        const XirPreludeEnum *schema = &xir_json_enums[i];
        if (strcmp(schema->name, name)) continue;
        if (row->variant_count != schema->variant_count || !row->variants) return false;
        for (uint32_t v = 0; v < row->variant_count; ++v) {
            if (row->variants[v].field_count || !json_codec_text(row->variants[v].name, schema->variants[v]))
                return false;
        }
        return true;
    }
    return false;
}

static bool json_codec_function(const XrXirModule *module, uint32_t function, uint32_t owner,
    const char *name) {
    if (function >= module->function_count || function == module->declarations->entry_function)
        return false;
    const XrXirFunctionIdentity *identity = &module->declarations->functions[function];
    const XrXirFunction *body = &module->functions[function];
    return identity->module == owner && identity->exported == 1 && !identity->nominal_owner &&
        !identity->native_callable && !identity->capture_owner && !identity->capture_count &&
        !identity->cleanup_owner && !identity->method_kind && !identity->test_role &&
        !(identity->promises & (XR_XIR_FUNCTION_GENERATOR | XR_XIR_FUNCTION_REST |
            XR_XIR_FUNCTION_PACKAGE_C_FLAGS)) &&
        !body->consume_parameter_count && !body->escaping_parameter_count &&
        body->block_count && body->blocks && body->instruction_count && body->instructions &&
        json_codec_text((XrXirLiteral){body->name, body->name_length}, name);
}

static bool json_codec_reader(const XrXirModule *module, uint32_t function, uint32_t owner,
    XrXirType result, XrXirType error, const char *name) {
    if (!json_codec_function(module, function, owner, name)) return false;
    const XrXirFunction *body = &module->functions[function];
    const XrXirGeneric *generic = &module->generics[function];
    return body->parameter_count == 1 && body->parameters && body->parameters[0] == XR_XIR_STRING &&
        body->result == result && body->error_type == error && !generic->parameter_count;
}

typedef enum JsonReaderResult {
    JSON_READER_ARRAY,
    JSON_READER_ARRAY_NULLABLE,
    JSON_READER_NULLABLE,
    JSON_READER_EXACT,
    JSON_READER_STRING_MAP,
    JSON_READER_STRING_MAP_NULLABLE,
} JsonReaderResult;

static const struct {
    XrXirType element;
    const char *declaration;
    JsonReaderResult result;
} json_special_readers[] = {
#define XR_XIR_JSON_SPECIAL_READER(name, container, element, declaration) \
    [XR_XIR_JSON_SPECIAL_READER_##name] = {element, declaration, JSON_READER_##container},
    XR_XIR_JSON_SPECIAL_READERS(XR_XIR_JSON_SPECIAL_READER)
#undef XR_XIR_JSON_SPECIAL_READER
};

static bool json_special_result_matches(const XrXirTypes *types, uint32_t reader, XrXirType result) {
    const XrXirType element = json_special_readers[reader].element;
    switch (json_special_readers[reader].result) {
    case JSON_READER_ARRAY: return xr_xir_array_element(types, result) == element;
    case JSON_READER_ARRAY_NULLABLE:
        return xr_xir_array_element(types, xr_xir_nullable_element(types, result)) == element;
    case JSON_READER_NULLABLE: return xr_xir_nullable_element(types, result) == element;
    case JSON_READER_EXACT: return result == element;
    case JSON_READER_STRING_MAP: return xr_xir_json_string_map_type(types, result, element);
    case JSON_READER_STRING_MAP_NULLABLE:
        return xr_xir_json_string_map_type(types, xr_xir_nullable_element(types, result), element);
    }
    return false;
}

XR_FUNC XrXirStatus xir_json_codec_site_signature(const XrXirModule *module,
    const XrXirJsonCodecSite *site) {
    static const char scalar_document[] =
        "stdlib-module-v1:module=4:json:path=32:" XR_XIR_JSON_PARSE_DOCUMENT;
    XR_STATIC_ASSERT(sizeof(XR_XIR_JSON_PARSE_DOCUMENT) - 1 == 32, "the canonical path length must match");
    if (!site || !module || !module->functions || !module->generics || !module->declarations ||
        !module->declarations->functions || !module->declarations->modules ||
        site->caller >= module->function_count)
        return XR_XIR_BAD_STRUCTURE;
    uint32_t owner = module->declarations->functions[site->caller].module;
    if (owner >= module->declarations->module_count) return XR_XIR_BAD_STRUCTURE;
    const XrXirSourceModule *scope = &module->declarations->modules[owner];
    if (scope->lexical_scope || scope->storage != XR_XIR_MODULE_FRESH_STORAGE ||
        !json_codec_text((XrXirLiteral){scope->name, scope->name_length}, scalar_document) ||
        !json_codec_function(module, site->caller, owner, "jsonParseScalarDocument"))
        return XR_XIR_BAD_TYPE;
    const XrXirFunction *body = &module->functions[site->caller];
    const XrXirGeneric *generic = &module->generics[site->caller];
    if (site->instruction >= body->instruction_count) return XR_XIR_BAD_STRUCTURE;
    if (body->parameter_count != 2 || !body->parameters || body->parameters[0] != XR_XIR_STRING ||
        body->result != (XrXirType)XR_XIR_TYPE_PARAMETER_BASE ||
        !json_codec_enum(module->types, body->parameters[1], "UnknownFields") ||
        !json_codec_enum(module->types, body->error_type, "ParseError") ||
        generic->parameter_count != 1 || !generic->constraints ||
        xr_xir_binder_kind(generic, 0) != XR_XIR_BINDER_TYPE ||
        generic->constraints[0].markers != XR_XIR_CONSTRAINT_JSON_DECODABLE ||
        generic->constraints[0].interface_count ||
        !json_codec_reader(module, site->integer_reader, owner, XR_XIR_I64,
            body->error_type, "jsonParseIntegerDocument") ||
        !json_codec_reader(module, site->float_reader, owner, XR_XIR_F64,
            body->error_type, "jsonParseFloatDocument") ||
        !json_codec_reader(module, site->bool_reader, owner, XR_XIR_BOOL,
            body->error_type, "jsonParseBoolDocument") ||
        !json_codec_reader(module, site->string_reader, owner, XR_XIR_STRING,
            body->error_type, "jsonParseStringDocument"))
        return XR_XIR_BAD_TYPE;
    for (uint32_t i = 0; i < XR_XIR_JSON_SPECIAL_READER_COUNT; ++i) {
        if (!site->special_readers[i]) continue;
        uint32_t index = site->special_readers[i] - 1;
        if (index >= module->function_count) return XR_XIR_BAD_TYPE;
        XrXirType result = module->functions[index].result;
        if (!json_special_result_matches(module->types, i, result) ||
            !json_codec_reader(module, index, owner, result, body->error_type, json_special_readers[i].declaration))
            return XR_XIR_BAD_TYPE;
    }
    return XR_XIR_OK;
}

XR_FUNC XrXirStatus xir_json_codec_select_reader(const XrXirTypes *types, const XrXirJsonCodecSite *site,
    XrXirType result, uint32_t *selected) {
    if (!site || !selected) return XR_XIR_BAD_STRUCTURE;
    switch (result) {
    case XR_XIR_I64:
        *selected = site->integer_reader;
        return XR_XIR_OK;
    case XR_XIR_F64:
        *selected = site->float_reader;
        return XR_XIR_OK;
    case XR_XIR_BOOL:
        *selected = site->bool_reader;
        return XR_XIR_OK;
    case XR_XIR_STRING:
        *selected = site->string_reader;
        return XR_XIR_OK;
    default: break;
    }
    for (uint32_t i = 0; i < XR_XIR_JSON_SPECIAL_READER_COUNT; ++i) {
        if (!site->special_readers[i] || !json_special_result_matches(types, i, result)) continue;
        *selected = site->special_readers[i] - 1;
        return XR_XIR_OK;
    }
    return XR_XIR_UNSUPPORTED;
}

XR_FUNC XrXirStatus xir_json_class_constructor_signature(const XrXirModule *module,
    uint32_t caller, XrXirType type, uint32_t constructor, const char **reason) {
    if (!module || !module->functions || !module->declarations || !module->declarations->functions ||
        !module->declarations->modules || caller >= module->function_count || constructor >= module->function_count ||
        !module->types || !module->types->nominals || !module->types->nominals->declarations)
        return XR_XIR_BAD_STRUCTURE;
    const XrXirTypeNode *node = xr_xir_type_node(module->types, type);
    if (!node || node->kind != XR_XIR_TYPE_NOMINAL || node->nominal.declaration >= module->types->nominals->count)
        return XR_XIR_BAD_TYPE;
    const XrXirNominalDeclaration *nominal = &module->types->nominals->declarations[node->nominal.declaration];
    if (nominal->kind != XR_XIR_NOMINAL_CLASS || !(nominal->flags & XR_XIR_NOMINAL_DERIVE_JSON) ||
        node->nominal.argument_count || nominal->parameter_count || nominal->parent || nominal->native.native_id) {
        if (reason) *reason = "JSON class decoding requires a concrete @derive(JSON) class without a base class";
        return XR_XIR_BAD_TYPE;
    }

    const XrXirDeclarations *declarations = module->declarations;
    const XrXirFunctionIdentity *identity = &declarations->functions[constructor];
    const XrXirFunction *function = &module->functions[constructor];
    uint32_t caller_module = declarations->functions[caller].module;
    if (identity->module >= declarations->module_count || caller_module >= declarations->module_count)
        return XR_XIR_BAD_STRUCTURE;
    const XrXirSourceModule *owner = &declarations->modules[identity->module];
    if (!nominal->module.bytes || !owner->name || nominal->module.length != owner->name_length ||
        memcmp(nominal->module.bytes, owner->name, owner->name_length) ||
        identity->nominal_owner != node->nominal.declaration + 1 || identity->method_kind != XR_XIR_CONSTRUCTOR ||
        identity->member_access != XR_XIR_MEMBER_PUBLIC || identity->native_callable ||
        identity->capture_owner || identity->capture_count || identity->cleanup_owner || identity->test_role ||
        (identity->module != caller_module && (!identity->exported ||
            !xr_xir_module_imports(declarations, caller_module, identity->module))) ||
        !json_codec_text((XrXirLiteral){function->name, function->name_length}, "init")) {
        if (reason) *reason = "JSON class decoding requires an accessible public explicit constructor";
        return XR_XIR_BAD_TYPE;
    }
    if (function->result != type || function->error_type != XR_XIR_NEVER ||
        function->consume_parameter_count || function->escaping_parameter_count ||
        (module->generics && module->generics[constructor].parameter_count) ||
        !(identity->promises & XR_XIR_FUNCTION_NO_SUSPEND) ||
        (identity->promises & (XR_XIR_FUNCTION_GENERATOR | XR_XIR_FUNCTION_REST))) {
        if (reason) *reason = "JSON class constructor must take ordinary READ parameters and cannot throw or suspend";
        return XR_XIR_BAD_TYPE;
    }
    if (function->parameter_count != nominal->field_count ||
        (nominal->field_count && (!nominal->fields || !function->parameters))) {
        if (reason) *reason = "JSON class constructor parameters must match the declared fields";
        return XR_XIR_BAD_TYPE;
    }
    return XR_XIR_OK;
}

static XrXirStatus json_class_constructor_prove(const XrXirCompileContext *context,
    const XrXirProofContext *proof, const XrXirConstruction *construction,
    XrXirType type, uint32_t constructor, uint32_t *field_parameters, XrCompileRequestControl *control) {
    if (!context || !construction || !proof || proof->owner.kind != XR_XIR_CONTEXT_FUNCTION ||
        proof->owner.member) return XR_XIR_BAD_STRUCTURE;
    const XrXirModule *module = proof->module;
    uint32_t caller = proof->owner.declaration;
    XrXirStatus status = xir_json_class_constructor_signature(module, caller, type, constructor, NULL);
    if (status != XR_XIR_OK) return status;
    status = xr_xir_compile_type_access(context, module, caller, type);
    if (status != XR_XIR_OK) return status;

    uint32_t declaration = xr_xir_type_node(module->types, type)->nominal.declaration;
    const XrXirNominalDeclaration *nominal = &module->types->nominals->declarations[declaration];
    const XrXirConstructionRow *row = xr_xir_compile_construction_row(construction, declaration);
    if (!row || row->field_count != nominal->field_count || (row->field_count && !row->field_initializers))
        return XR_XIR_BAD_STRUCTURE;
    if (row->default_initializer) return XR_XIR_BAD_TYPE;

    const XrXirDefaultTable *defaults = module->defaults;
    if ((defaults && defaults->count && !defaults->records) ||
        (module->declarations->parameter_name_count && !module->declarations->parameter_names))
        return XR_XIR_BAD_STRUCTURE;
    uint32_t visited = 0;
    for (uint32_t i = 0; defaults && i < defaults->count; ++i) {
        status = xir_receive_step(control, &visited);
        if (status != XR_XIR_OK) return status;
        if (defaults->records[i].owner == constructor) return XR_XIR_BAD_TYPE;
    }

    const XrXirParameterNames *names = xr_xir_parameter_names_find(module->declarations,
        XR_XIR_PARAMETER_FUNCTION, constructor, 0);
    if (!names || names->parameter_offset || names->count != nominal->field_count ||
        (names->count && !names->names)) return XR_XIR_BAD_TYPE;
    const XrXirFunction *function = &module->functions[constructor];
    uint32_t work = context->limits.instructions;
    for (uint32_t f = 0; f < row->field_count; ++f) {
        const XrXirNominalField *field = &nominal->fields[f];
        if (row->field_initializers[f] || (field->flags & (XR_XIR_FIELD_PRIVATE | XR_XIR_FIELD_PROTECTED)) ||
            !field->name.bytes || !field->name.length) return XR_XIR_BAD_TYPE;
        bool matched = false;
        for (uint32_t p = 0; p < names->count; ++p) {
            status = xir_receive_step(control, &visited);
            if (status != XR_XIR_OK) return status;
            if (!work) return XR_XIR_BUDGET;
            --work;
            XrXirLiteral parameter = names->names[p];
            if (!parameter.bytes || parameter.length != field->name.length ||
                memcmp(parameter.bytes, field->name.bytes, parameter.length)) continue;
            if (matched || function->parameters[p] != field->type) return XR_XIR_BAD_TYPE;
            matched = true;
            if (field_parameters) field_parameters[f] = p;
        }
        if (!matched) return XR_XIR_BAD_TYPE;
    }
    return XR_XIR_OK;
}

XR_FUNC XrXirStatus xir_json_class_constructor_prove(const XrXirCompileContext *context,
    const XrXirProofContext *proof, const XrXirConstruction *construction,
    XrXirType type, uint32_t constructor, XrCompileRequestControl *control) {
    return json_class_constructor_prove(context, proof, construction, type, constructor, NULL, control);
}

XR_FUNC bool xir_json_class_forwarder_signature(const XrXirModule *module, uint32_t forwarder) {
    if (!module || !module->functions || !module->generics || forwarder >= module->function_count || !module->declarations ||
        !module->declarations->functions) return false;
    const XrXirFunction *function = &module->functions[forwarder];
    const XrXirGeneric *generic = &module->generics[forwarder];
    const XrXirFunctionIdentity *identity = &module->declarations->functions[forwarder];
    return function->result == XR_XIR_TYPE_PARAMETER_BASE && generic->parameter_count == 1 &&
        xr_xir_binder_kind(generic, 0) == XR_XIR_BINDER_TYPE && generic->constraints &&
        generic->constraints[0].markers == XR_XIR_CONSTRAINT_JSON_DECODABLE &&
        !generic->constraints[0].interface_count && !identity->nominal_owner &&
        !identity->capture_owner && !identity->cleanup_owner && !identity->native_callable &&
        !(identity->promises & (XR_XIR_FUNCTION_GENERATOR | XR_XIR_FUNCTION_REST));
}

XR_FUNC bool xir_json_class_forwarder_access(const XrXirModule *module, uint32_t caller,
    uint32_t forwarder) {
    if (!module || !module->declarations || !module->declarations->modules ||
        !module->declarations->functions || caller >= module->function_count ||
        forwarder >= module->function_count) return false;
    const XrXirDeclarations *declarations = module->declarations;
    uint32_t requester = declarations->functions[caller].module;
    const XrXirFunctionIdentity *target = &declarations->functions[forwarder];
    if (requester >= declarations->module_count || target->module >= declarations->module_count)
        return false;
    return requester == target->module || (target->exported && !target->member_access &&
        xr_xir_module_imports(declarations, requester, target->module));
}

/* Every queued function carries the same open type binder, error type and
 * declaration module. Visit cycles once and consume the normal compile budget. */
XR_FUNC XrXirStatus xir_json_class_forwarder_prove(const XrXirCompileContext *context,
    const XrXirModule *module, const XrXirJsonCodecSite *site, uint32_t forwarder,
    XrCompileRequestControl *control) {
    if (!xir_compile_context_valid(context)) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status = xir_receive_poll(control);
    if (status != XR_XIR_OK) return status;
    if (!module || !site || site->caller >= module->function_count || forwarder == site->caller ||
        !xir_json_class_forwarder_signature(module, forwarder)) return XR_XIR_UNSUPPORTED;
    if (module->function_count > context->limits.functions) return XR_XIR_BUDGET;
    const XrXirDeclarations *declarations = module->declarations;
    uint32_t owner = declarations->functions[forwarder].module;
    uint32_t parser_module = declarations->functions[site->caller].module;
    if (!declarations->modules || owner >= declarations->module_count ||
        parser_module >= declarations->module_count) return XR_XIR_BAD_STRUCTURE;
    const XrXirType error_type = module->functions[site->caller].error_type;
    if (module->functions[forwarder].error_type != error_type ||
        !xr_xir_module_imports(declarations, owner, parser_module)) return XR_XIR_UNSUPPORTED;

    uint32_t *queue = xir_compile_calloc(context, module->function_count, sizeof(*queue), &status);
    if (!queue) return status;
    uint8_t *seen = xir_compile_calloc(context, module->function_count, sizeof(*seen), &status);
    if (!seen) {
        xr_compile_resources_free(queue);
        return status;
    }
    queue[0] = forwarder;
    seen[forwarder] = 1;
    uint32_t count = 1, progress = 0, work = context->limits.instructions;
    bool found = false;
    for (uint32_t f = 0; status == XR_XIR_OK && !found && f < count; ++f) {
        uint32_t current = queue[f];
        const XrXirFunction *function = &module->functions[current];
        const XrXirGeneric *generic = &module->generics[current];
        if (!function->instructions || !generic->arguments) continue;
        for (uint32_t i = 0; i < function->instruction_count; ++i) {
            status = xir_receive_step(control, &progress);
            if (status != XR_XIR_OK) break;
            if (!work) { status = XR_XIR_BUDGET; break; }
            --work;
            const XrXirInstruction *op = &function->instructions[i];
            if (op->op != XR_XIR_INVOKE || op->type != XR_XIR_TYPE_PARAMETER_BASE ||
                op->immediate < 0 || (uint64_t)op->immediate >= module->function_count ||
                op->type_arguments[1] != 1 || op->type_arguments[0] >= generic->argument_count ||
                generic->arguments[op->type_arguments[0]] != XR_XIR_TYPE_PARAMETER_BASE) continue;
            uint32_t target = (uint32_t)op->immediate;
            if (target == site->caller) { found = true; break; }
            if (seen[target] || declarations->functions[target].module != owner ||
                module->functions[target].error_type != error_type ||
                !xir_json_class_forwarder_signature(module, target)) continue;
            seen[target] = 1;
            queue[count++] = target;
        }
    }
    xr_compile_resources_free(seen);
    xr_compile_resources_free(queue);
    return status == XR_XIR_OK && !found ? XR_XIR_UNSUPPORTED : status;
}

XR_FUNC XrXirStatus xir_json_class_reader_prove(const XrXirCompileContext *context,
    const XrXirModule *module, const XrXirConstruction *construction, XrXirType type,
    uint32_t target, XrCompileRequestControl *control) {
    if (!xir_compile_context_valid(context)) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status = xir_receive_poll(control);
    if (status != XR_XIR_OK) return status;
    const XrXirJsonCodecSite *site = xir_json_codec_site(construction);
    if (!module || !site || site->caller >= module->function_count || target >= module->function_count ||
        !module->declarations || !module->declarations->functions || !module->declarations->modules ||
        !xr_xir_type_is_class(module->types, type)) return XR_XIR_UNSUPPORTED;
    bool parser = target == site->caller;
    uint32_t count, progress = 0;
    const XrXirJsonRecordReader *rows = xir_json_record_readers(construction, &count);
    for (uint32_t r = 0; r < count; ++r) {
        status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) return status;
        if (rows[r].result == type &&
            (parser || module->declarations->functions[target].module == rows[r].module) &&
            xir_json_record_reader_owns_result(module, &rows[r]))
            return parser ? XR_XIR_OK : xir_json_class_forwarder_prove(context, module, site, target, control);
    }
    return XR_XIR_UNSUPPORTED;
}

XR_FUNC XrXirStatus xir_json_decode_scalar_providers(const XrXirModule *module,
    const XrXirConstruction *construction, uint32_t caller, bool with_policy,
    uint32_t providers[XR_XIR_JSON_DECODE_SCALAR_COUNT], XrCompileRequestControl *control) {
    static const struct {
        XrXirType payload;
        const char *plain, *policy;
    } expected[XR_XIR_JSON_DECODE_SCALAR_COUNT] = {
        {XR_XIR_I64, "jsonDecodeIntegerValue", "jsonDecodeIntegerValueWithPolicy"},
        {XR_XIR_F64, "jsonDecodeFloatValue", "jsonDecodeFloatValueWithPolicy"},
        {XR_XIR_BOOL, "jsonDecodeBoolValue", "jsonDecodeBoolValueWithPolicy"},
        {XR_XIR_STRING, "jsonDecodeStringValue", "jsonDecodeStringValueWithPolicy"},
    };
    const XrXirJsonCodecSite *site = xir_json_codec_site(construction);
    if (!module || !providers || !site || caller >= module->function_count ||
        !module->functions || !module->generics || !module->types ||
        !module->declarations || !module->declarations->functions ||
        site->caller >= module->function_count) return XR_XIR_BAD_STRUCTURE;
    const XrXirDeclarations *declarations = module->declarations;
    const uint32_t owner = declarations->functions[site->caller].module;
    if (!xr_xir_module_imports(declarations, declarations->functions[caller].module, owner))
        return XR_XIR_BAD_TYPE;
    XrXirType policy = XR_XIR_UNIT;
    uint32_t arity = with_policy ? 2 : 1;
    if (with_policy) {
        XrXirStatus status = xir_json_decode_policy(module, construction, caller, &policy);
        if (status != XR_XIR_OK) return status;
    }

    for (uint32_t slot = 0; slot < XR_XIR_JSON_DECODE_SCALAR_COUNT; ++slot) providers[slot] = UINT32_MAX;
    uint32_t progress = 0, count = 0;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        XrXirStatus status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) return status;
        if (declarations->functions[f].module != owner) continue;
        const XrXirFunction *body = &module->functions[f];
        const XrXirLiteral name = {body->name, body->name_length};
        for (uint32_t slot = 0; slot < XR_XIR_JSON_DECODE_SCALAR_COUNT; ++slot) {
            const char *choice = with_policy ? expected[slot].policy : expected[slot].plain;
            if (!json_codec_text(name, choice)) continue;
            if (providers[slot] != UINT32_MAX || !json_codec_function(module, f, owner, choice) ||
                body->parameter_count != arity || !body->parameters || body->parameters[0] != XR_XIR_JSON_VALUE ||
                (with_policy && body->parameters[1] != policy) ||
                body->error_type != XR_XIR_NEVER || module->generics[f].parameter_count ||
                xr_xir_nullable_element(module->types, body->result) != expected[slot].payload)
                return XR_XIR_BAD_TYPE;
            providers[slot] = f;
            ++count;
            break;
        }
    }
    return count == XR_XIR_JSON_DECODE_SCALAR_COUNT ? XR_XIR_OK : XR_XIR_UNSUPPORTED;
}

XR_FUNC XrXirStatus xir_json_decode_scalar_dispatch(const XrXirModule *module, const XrXirTypes *actual_types,
    const XrXirConstruction *construction, uint32_t caller, XrXirType result, bool with_policy, uint32_t *selected,
    XrCompileRequestControl *control) {
    uint32_t providers[XR_XIR_JSON_DECODE_SCALAR_COUNT];
    XrXirStatus status = xir_json_decode_scalar_providers(module, construction, caller, with_policy, providers, control);
    if (status != XR_XIR_OK) return status;
    XrXirType actual = xr_xir_nullable_element(actual_types, result);
    for (uint32_t slot = 0; slot < XR_XIR_JSON_DECODE_SCALAR_COUNT; ++slot) {
        uint32_t target = providers[slot];
        XrXirType expected = xr_xir_nullable_element(module->types, module->functions[target].result);
        if (actual != expected) continue;
        *selected = target;
        return XR_XIR_OK;
    }
    return XR_XIR_UNSUPPORTED;
}

XR_FUNC bool xir_json_record_reader_owns_result(const XrXirModule *module, const XrXirJsonRecordReader *reader) {
    if (reader->module >= module->declarations->module_count ||
        (!xr_xir_type_is_struct(module->types, reader->result) && !xr_xir_type_is_class(module->types, reader->result)))
        return false;
    const XrXirTypeNode *type = xr_xir_type_node(module->types, reader->result);
    const XrXirNominalDeclaration *declaration = &module->types->nominals->declarations[type->nominal.declaration];
    const XrXirSourceModule *scope = &module->declarations->modules[reader->module];
    return declaration->module.bytes && scope->name && declaration->module.length &&
        declaration->module.length == scope->name_length &&
        !memcmp(declaration->module.bytes, scope->name, scope->name_length);
}

XR_FUNC XrXirStatus xir_json_decode_policy(const XrXirModule *module, const XrXirConstruction *construction,
    uint32_t caller, XrXirType *policy) {
    const XrXirJsonCodecSite *site = xir_json_codec_site(construction);
    if (!module || !site || caller >= module->function_count || site->caller >= module->function_count ||
        !module->functions || !module->declarations || !module->declarations->functions) return XR_XIR_BAD_STRUCTURE;
    const XrXirFunction *parser = &module->functions[site->caller];
    const XrXirDeclarations *declarations = module->declarations;
    if (parser->parameter_count != 2 || !parser->parameters ||
        !json_codec_enum(module->types, parser->parameters[1], "UnknownFields") ||
        !xr_xir_module_imports(declarations, declarations->functions[caller].module,
            declarations->functions[site->caller].module)) return XR_XIR_BAD_TYPE;
    *policy = parser->parameters[1];
    return XR_XIR_OK;
}

XR_FUNC XrXirOp xir_json_materialized_reader_kind(const XrXirModule *module, const XrXirJsonRecordReader *row) {
    if (row->function >= module->function_count) return XR_XIR_OP_COUNT;
    const XrXirFunction *body = &module->functions[row->function];
    if (body->parameter_count != 2 || !body->parameters) return XR_XIR_OP_COUNT;
    if (body->parameters[0] == XR_XIR_JSON_VALUE) return XR_XIR_JSON_DECODE_VALUE;
    if (xr_xir_json_object_type(module->types, body->parameters[0])) return XR_XIR_JSON_DECODE_OBJECT;
    return XR_XIR_OP_COUNT;
}

XR_FUNC XrXirStatus xir_json_materialized_dispatch(const XrXirModule *module, const XrXirTypes *actual_types,
    const XrXirConstruction *construction, uint32_t caller, XrXirOp kind, XrXirType result, uint32_t *selected,
    XrCompileRequestControl *control) {
    if (!xr_xir_op_json_materialized_decode(kind)) return XR_XIR_BAD_STRUCTURE;
    XrXirType policy;
    XrXirStatus status = xir_json_decode_policy(module, construction, caller, &policy);
    if (status != XR_XIR_OK) return status;
    XrXirType payload = xr_xir_nullable_element(actual_types, result);
    if (!xr_xir_type_is_struct(actual_types, payload))
        return kind == XR_XIR_JSON_DECODE_VALUE ? xir_json_decode_scalar_dispatch(module, actual_types,
            construction, caller, result, true, selected, control) : XR_XIR_UNSUPPORTED;
    if (xr_xir_type_node(actual_types, payload)->nominal.argument_count) return XR_XIR_UNSUPPORTED;
    uint32_t count, progress = 0;
    const XrXirJsonRecordReader *rows = xir_json_record_readers(construction, &count);
    uint32_t found = UINT32_MAX;
    for (uint32_t i = 0; i < count; ++i) {
        status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) return status;
        const XrXirJsonRecordReader *row = &rows[i];
        if (row->result != payload || xir_json_materialized_reader_kind(module, row) != kind ||
            !xir_json_record_reader_owns_result(module, row)) continue;
        const XrXirFunction *body = &module->functions[row->function];
        if (found != UINT32_MAX || body->parameters[1] != policy || body->error_type != XR_XIR_NEVER ||
            xr_xir_nullable_element(module->types, body->result) != payload) return XR_XIR_BAD_STRUCTURE;
        found = row->function;
    }
    if (found == UINT32_MAX) return XR_XIR_UNSUPPORTED;
    *selected = found;
    return XR_XIR_OK;
}

XR_FUNC XrXirStatus xir_json_codec_dispatch(const XrXirModule *module, const XrXirTypes *actual_types,
    const XrXirConstruction *construction, uint32_t caller, uint32_t instruction, XrXirType result,
    uint32_t *selected, uint32_t *arguments) {
    const XrXirJsonCodecSite *site = xir_json_codec_site_at(construction, caller, instruction);
    XrXirStatus status = xir_json_codec_select_reader(actual_types, site, result, selected);
    if (status != XR_XIR_UNSUPPORTED) {
        if (status == XR_XIR_OK) *arguments = 1;
        return status;
    }
    if ((!xr_xir_type_is_struct(actual_types, result) && !xr_xir_type_is_class(actual_types, result)) ||
        module->functions[caller].instructions[instruction].args[1] != 2) return XR_XIR_UNSUPPORTED;
    uint32_t count, reader = UINT32_MAX;
    const XrXirJsonRecordReader *rows = xir_json_record_readers(construction, &count);
    for (uint32_t i = 0; i < count; ++i) {
        if (rows[i].result != result || xir_json_materialized_reader_kind(module, &rows[i]) != XR_XIR_OP_COUNT ||
            !xir_json_record_reader_owns_result(module, &rows[i])) continue;
        if (reader != UINT32_MAX) return XR_XIR_BAD_STRUCTURE;
        reader = rows[i].function;
    }
    if (reader == UINT32_MAX) return XR_XIR_UNSUPPORTED;
    *selected = reader;
    *arguments = 2;
    return XR_XIR_OK;
}

XR_FUNC XrXirStatus xir_json_codec_site_default(const XrXirCompileContext *context,
    const XrXirModule *module, const XrXirJsonCodecSite *site) {
    const XrXirDeclarations *declarations = module->declarations;
    if (!declarations->parameter_names) return XR_XIR_BAD_STRUCTURE;
    const XrXirParameterNames *row = xr_xir_parameter_names_find(declarations,
        XR_XIR_PARAMETER_FUNCTION, site->caller, 0);
    if (!row || row->parameter_offset || row->count != 2 || !row->names ||
        !json_codec_text(row->names[0], "text") || !json_codec_text(row->names[1], "unknown"))
        return XR_XIR_BAD_STRUCTURE;

    const XrXirDefaultBinding *text = NULL, *unknown = NULL;
    XrXirStatus status = xr_xir_compile_default_lookup(context, module, site->caller, 0, &text);
    if (status == XR_XIR_OK)
        status = xr_xir_compile_default_lookup(context, module, site->caller, 1, &unknown);
    if (status != XR_XIR_OK) return status;
    if (text || !unknown || unknown->function >= module->function_count)
        return XR_XIR_BAD_STRUCTURE;

    /* The canonical enum validated by the signature puts Reject first. */
    const XrXirFunction *function = &module->functions[unknown->function];
    if (function->parameter_count || function->result != module->functions[site->caller].parameters[1] ||
        function->error_type != XR_XIR_NEVER || function->block_count != 1 ||
        !function->blocks || function->blocks[0].first || function->blocks[0].count != 2 ||
        function->instruction_count != 2 || !function->instructions)
        return XR_XIR_BAD_STRUCTURE;
    const XrXirInstruction *value = &function->instructions[0], *return_op = &function->instructions[1];
    return value->op == XR_XIR_ENUM_NEW && value->type == function->result &&
        !value->immediate && !value->args[0] && !value->args[1] &&
        return_op->op == XR_XIR_RETURN && !return_op->args[0] ? XR_XIR_OK : XR_XIR_BAD_STRUCTURE;
}

static bool json_record_reader_scan(const XrXirModule *module, const XrXirJsonCodecSite *site,
    const XrXirFunction *body) {
    const XrXirBlock *entry = &body->blocks[0];
    if (entry->first || !entry->count || entry->count > body->instruction_count) return false;
    const XrXirInstruction *op = &body->instructions[entry->count - 1];
    const uint32_t parser_module = module->declarations->functions[site->caller].module;
    if (op->op != XR_XIR_INVOKE || op->immediate < 0 || (uint64_t)op->immediate >= module->function_count ||
        op->type_arguments[0] || op->type_arguments[1] || op->args[1] != 4 || !body->operands ||
        op->args[0] > body->operand_count || body->operand_count - op->args[0] < 4 ||
        body->operands[op->args[0]] != 0 || body->operands[op->args[0] + 3] != 1 ||
        !json_codec_function(module, (uint32_t)op->immediate, parser_module, "jsonParseRecordTokens")) return false;
    const XrXirFunction *scanner = &module->functions[op->immediate];
    return scanner->parameter_count == 4 && scanner->parameters &&
        !module->generics[op->immediate].parameter_count &&
        scanner->parameters[0] == XR_XIR_STRING && scanner->parameters[1] == scanner->result &&
        xr_xir_array_element(module->types, scanner->result) == XR_XIR_STRING &&
        xr_xir_array_element(module->types, scanner->parameters[2]) == XR_XIR_I64 &&
        scanner->parameters[3] == body->parameters[1] && scanner->error_type == body->error_type &&
        op->type == scanner->result;
}

typedef struct JsonClassReaderSchema {
    XrXirType root;
    const uint8_t *constructed;
    uint32_t count;
} JsonClassReaderSchema;

static XrXirStatus json_class_reader_schema(void *owner, XrXirType type) {
    const JsonClassReaderSchema *schema = owner;
    uint32_t index = (uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE;
    if (type == schema->root || (index < schema->count && schema->constructed[index])) return XR_XIR_OK;
    return XR_XIR_UNSUPPORTED;
}

static bool json_class_reader_constructor(const XrXirModule *module, const XrXirInstruction *op) {
    return (op->op == XR_XIR_CALL || op->op == XR_XIR_INVOKE) && op->immediate >= 0 &&
        (uint64_t)op->immediate < module->function_count &&
        module->declarations->functions[op->immediate].method_kind == XR_XIR_CONSTRUCTOR;
}

/* Match ready objects in the reverse of declaration order. Constructor
 * formal order can differ, so use the checked field/name correspondence. */
static XrXirStatus json_class_reader_children(const XrXirModule *module, const XrXirFunction *body,
    uint32_t index, const uint32_t *fields, uint32_t *ready, uint32_t *count, XrCompileRequestControl *control) {
    const XrXirInstruction *call = &body->instructions[index];
    const XrXirFunction *constructor = &module->functions[call->immediate];
    if (call->args[1] != constructor->parameter_count || call->args[0] > body->operand_count ||
        call->args[1] > body->operand_count - call->args[0] || (call->args[1] && !body->operands))
        return XR_XIR_BAD_STRUCTURE;
    uint32_t progress = 0;
    for (uint32_t f = constructor->parameter_count; f > 0; --f) {
        XrXirStatus status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) return status;
        uint32_t p = fields[f - 1];
        XrXirType child = constructor->parameters[p];
        if (!xr_xir_type_is_class(module->types, child)) continue;
        uint32_t value = body->operands[call->args[0] + p];
        if (!*count || ready[*count - 1] != value || value < body->parameter_count ||
            body->instructions[value - body->parameter_count].type != child) return XR_XIR_BAD_TYPE;
        --*count;
    }
    ready[(*count)++] = index + body->parameter_count;
    return XR_XIR_OK;
}

static XrXirStatus json_class_reader_nested(const XrXirCompileContext *context,
    const XrXirProofContext *proof, const XrXirConstruction *construction, XrXirType type,
    uint32_t first, uint32_t result, uint32_t calls, uint32_t fields, XrCompileRequestControl *control) {
    const XrXirModule *module = proof->module;
    const XrXirFunction *body = &module->functions[proof->owner.declaration];
    XrXirStatus status = XR_XIR_OK;
    uint32_t *ready = xir_compile_calloc(context, calls, sizeof(*ready), &status);
    uint32_t *parameters = xir_compile_calloc(context, fields, sizeof(*parameters), &status);
    uint8_t *constructed = xir_compile_calloc(context, module->types->count, sizeof(*constructed), &status);
    uint32_t progress = 0, count = 0;
    for (uint32_t i = first; status == XR_XIR_OK && i <= result; ++i) {
        status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) break;
        const XrXirInstruction *call = &body->instructions[i];
        if (!json_class_reader_constructor(module, call)) continue;
        status = json_class_constructor_prove(context, proof, construction, call->type,
            (uint32_t)call->immediate, parameters, control);
        if (status == XR_XIR_OK)
            status = json_class_reader_children(module, body, i, parameters, ready, &count, control);
        if (status == XR_XIR_OK) constructed[(uint32_t)call->type - XR_XIR_CONSTRUCTED_TYPE_BASE] = 1;
    }
    if (status == XR_XIR_OK && (count != 1 || ready[0] != result + body->parameter_count)) status = XR_XIR_BAD_TYPE;
    if (status == XR_XIR_OK) {
        JsonClassReaderSchema schema = {type, constructed, module->types->count};
        status = xir_compile_json_constructor_schema(context, proof, type, json_class_reader_schema, &schema, control);
    }
    xr_compile_resources_free(constructed);
    xr_compile_resources_free(parameters);
    xr_compile_resources_free(ready);
    return status;
}

/* Typed screening finishes before the terminal block, whose ordered
 * constructor results are consumed exactly once by their declared parents. */
static XrXirStatus json_class_reader_result(const XrXirCompileContext *context,
    const XrXirProofContext *proof, const XrXirConstruction *construction,
    XrXirType type, uint32_t result, XrCompileRequestControl *control) {
    const XrXirModule *module = proof->module;
    const XrXirFunction *body = &module->functions[proof->owner.declaration];
    const XrXirInstruction *root = &body->instructions[result];
    if (root->op != XR_XIR_CALL || root->type != type || !json_class_reader_constructor(module, root))
        return XR_XIR_BAD_TYPE;

    uint32_t progress = 0;
    const XrXirBlock *terminal = NULL;
    for (uint32_t b = 1; b < body->block_count; ++b) {
        XrXirStatus status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) return status;
        const XrXirBlock *block = &body->blocks[b];
        if (block->first && block->first <= result && block->count > result - block->first) {
            if (block->count - (result - block->first) != 2) return XR_XIR_BAD_TYPE;
            terminal = block;
            break;
        }
    }
    if (!terminal) return XR_XIR_BAD_TYPE;

    uint32_t calls = 0, fields = 0;
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        XrXirStatus status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) return status;
        const XrXirInstruction *op = &body->instructions[i];
        if (!json_class_reader_constructor(module, op)) continue;
        if (i < terminal->first || i > result || op->op != XR_XIR_CALL) return XR_XIR_BAD_TYPE;
        ++calls;
        uint32_t parameters = module->functions[op->immediate].parameter_count;
        if (parameters > fields) fields = parameters;
    }
    if (calls > 1) {
        if (terminal->panic || terminal->frontier) return XR_XIR_BAD_TYPE;
        return json_class_reader_nested(context, proof, construction, type, terminal->first, result,
            calls, fields, control);
    }

    XrXirStatus status = xir_json_class_constructor_prove(context, proof, construction, type,
        (uint32_t)root->immediate, control);
    JsonClassReaderSchema schema = {.root=type};
    return status == XR_XIR_OK ?
        xir_compile_json_constructor_schema(context, proof, type, json_class_reader_schema, &schema, control) : status;
}

static bool json_object_reader_return(const XrXirFunction *body, uint32_t result, XrXirType exact) {
    const XrXirInstruction *output = &body->instructions[result];
    if (output->type != body->result || output->op != XR_XIR_PHI || !body->operands ||
        output->args[0] > body->operand_count || body->operand_count - output->args[0] < 4 || output->args[1] != 4)
        return false;
    bool some = false, none = false;
    for (uint32_t i = 1; i < 4; i += 2) {
        uint32_t id = body->operands[output->args[0] + i];
        if (id < body->parameter_count || id - body->parameter_count >= result) return false;
        const XrXirInstruction *input = &body->instructions[id - body->parameter_count];
        if (input->type != body->result) return false;
        if (input->op == XR_XIR_NULLABLE_NONE) none = true;
        else if (input->op == XR_XIR_NULLABLE_SOME && input->args[0] >= body->parameter_count &&
            input->args[0] < id) {
            const XrXirInstruction *value = &body->instructions[input->args[0] - body->parameter_count];
            if (value->op != XR_XIR_STRUCT_NEW || value->type != exact) return false;
            some = true;
        } else return false;
    }
    return some && none;
}

XR_FUNC XrXirStatus xir_json_record_readers_verify(const XrXirCompileContext *context, const XrXirModule *module,
    const XrXirConstruction *construction, XrCompileRequestControl *control) {
    uint32_t count, progress = 0;
    const XrXirJsonRecordReader *rows = xir_json_record_readers(construction, &count);
    const XrXirJsonCodecSite *site = xir_json_codec_site(construction);
    if (count && (!site || count > module->function_count)) return XR_XIR_BAD_STRUCTURE;
    for (uint32_t r = 0; r < count; ++r) {
        const XrXirJsonRecordReader *row = &rows[r];
        if (row->module >= module->declarations->module_count || row->function >= module->function_count ||
            row->function == module->declarations->entry_function ||
            row->function == module->declarations->modules[row->module].initializer) return XR_XIR_BAD_STRUCTURE;
        const XrXirFunctionIdentity *identity = &module->declarations->functions[row->function];
        const XrXirFunction *body = &module->functions[row->function], *parser = &module->functions[site->caller];
        bool materialized = xir_json_materialized_reader_kind(module, row) != XR_XIR_OP_COUNT;
        if (identity->module != row->module || identity->exported || identity->nominal_owner ||
            identity->member_access || identity->native_callable || identity->capture_owner ||
            identity->capture_count || identity->cleanup_owner || identity->method_kind || identity->test_role ||
            identity->promises || module->generics[row->function].parameter_count ||
            body->consume_parameter_count || body->escaping_parameter_count || body->parameter_count != 2 ||
            !body->parameters || body->parameters[1] != parser->parameters[1] ||
            !body->blocks || !body->block_count || !body->instructions || !body->instruction_count) return XR_XIR_BAD_TYPE;
        if (materialized) {
            if (!xr_xir_type_is_struct(module->types, row->result) ||
                !xir_json_record_reader_owns_result(module, row) || body->error_type != XR_XIR_NEVER ||
                xr_xir_nullable_element(module->types, body->result) != row->result) return XR_XIR_BAD_TYPE;
        } else if (body->parameters[0] != XR_XIR_STRING || body->result != row->result ||
            body->error_type != parser->error_type || !json_record_reader_scan(module, site, body)) return XR_XIR_BAD_TYPE;
        bool derived = xr_xir_type_is_class(module->types, row->result);
        XrXirProofContext proof = {module, {XR_XIR_CONTEXT_FUNCTION, row->function, 0}};
        uint32_t returned = 0;
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            XrXirStatus status = xir_receive_step(control, &progress);
            if (status != XR_XIR_OK) return status;
            const XrXirInstruction *op = &body->instructions[i];
            if (op->op != XR_XIR_RETURN) continue;
            if (++returned != 1 || op->args[0] < body->parameter_count ||
                op->args[0] - body->parameter_count >= i) return XR_XIR_BAD_STRUCTURE;
            uint32_t result = op->args[0] - body->parameter_count;
            const XrXirInstruction *value = &body->instructions[result];
            if (materialized) {
                if (!json_object_reader_return(body, result, row->result)) return XR_XIR_BAD_TYPE;
            } else if (derived) {
                if (result + 1 != i) return XR_XIR_BAD_TYPE;
                status = json_class_reader_result(context, &proof, construction, row->result, result, control);
                if (status != XR_XIR_OK) return status;
            } else if (value->op != XR_XIR_STRUCT_NEW || value->type != row->result) return XR_XIR_BAD_TYPE;
        }
        if (!returned) return XR_XIR_BAD_STRUCTURE;
        if (!derived) {
            XrXirStatus status = xr_xir_compile_type_markers_prove(context, &proof, row->result,
                XR_XIR_CONSTRAINT_JSON_DECODABLE);
            if (status != XR_XIR_OK) return status;
        }
    }
    return XR_XIR_OK;
}
