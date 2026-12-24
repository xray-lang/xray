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
#include "../types/xcompile_memory.h"
#include "xxir_construction.h"
#include "xxir_instruction_flow.h"
#include "../types/xty_json_domain.h"
#include "../types/xty_nominal.h"
#include "xxir_operand_roles.h"
#include "xxir_prelude_source_internal.h"
#include "../types/xty_pool.h"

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
        !identity->method_kind && !identity->test_role &&
        !(identity->promises & (XR_XIR_FUNCTION_GENERATOR | XR_XIR_FUNCTION_REST |
            XR_XIR_FUNCTION_PACKAGE_C_FLAGS)) &&
        !body->consume_parameter_count && !body->escaping_parameter_count &&
        body->block_count && body->blocks && body->instruction_count && body->instructions &&
        json_codec_text((XrXirLiteral){body->name, body->name_length}, name);
}

XR_FUNC XrXirType xir_json_with_rest_payload(const XrXirTypes *types, XrXirType result) {
    if (!xr_xir_type_is_struct(types, result)) return XR_XIR_UNIT;
    const XrXirTypeNode *type = xr_xir_type_node(types, result);
    if (type->nominal.argument_count != 1 || !type->nominal.arguments) return XR_XIR_UNIT;
    const XrXirNominalDeclaration *row = &types->nominals->declarations[type->nominal.declaration];
    if (!row->exported || row->flags || row->parameter_count != 1 || row->field_count != 2 || !row->fields ||
        row->fields[0].flags != XR_XIR_FIELD_MUTABLE || row->fields[1].flags != XR_XIR_FIELD_MUTABLE ||
        !json_codec_text(row->module, xir_json_types_canonical) || !json_codec_text(row->name, "WithRest") ||
        !json_codec_text(row->fields[0].name, "value") || row->fields[0].type != XR_XIR_TYPE_PARAMETER_BASE ||
        !json_codec_text(row->fields[1].name, "rest") || !xr_xir_json_object_type(types, row->fields[1].type))
        return XR_XIR_UNIT;
    return type->nominal.arguments[0];
}

XR_FUNC uint32_t xir_json_rest_provider(const XrXirModule *module, uint32_t caller) {
    static const char canonical[] = "stdlib-module-v1:module=4:json:path=24:" XR_XIR_JSON_REST_DOCUMENT;
    XR_STATIC_ASSERT(sizeof(XR_XIR_JSON_REST_DOCUMENT) - 1 == 24, "the canonical path length must match");
    if (!module || !module->declarations || caller >= module->function_count || !module->declarations->modules ||
        !module->declarations->functions) return UINT32_MAX;
    const XrXirDeclarations *declarations = module->declarations;
    uint32_t current = declarations->functions[caller].module;
    for (uint32_t i = 0; i < declarations->module_count; ++i) {
        const XrXirSourceModule *source = &declarations->modules[i];
        if (json_codec_text((XrXirLiteral){source->name, source->name_length}, canonical) &&
            xr_xir_module_imports(declarations, current, i)) return i;
    }
    return UINT32_MAX;
}

XR_FUNC uint32_t xir_json_rest_forwarder_parameter(const XrXirModule *module, uint32_t forwarder) {
    if (forwarder >= module->function_count || !module->generics || !module->declarations ||
        !module->declarations->functions) return UINT32_MAX;
    const XrXirFunction *body = &module->functions[forwarder];
    const XrXirFunctionIdentity *identity = &module->declarations->functions[forwarder];
    const XrXirGeneric *generic = &module->generics[forwarder];
    XrXirType record = xir_json_with_rest_payload(module->types, body->result);
    bool ordinary = !identity->nominal_owner && identity->method_kind == XR_XIR_NON_MEMBER;
    bool instance = identity->nominal_owner && identity->method_kind == XR_XIR_READ_METHOD;
    if (!xr_xir_type_is_parameter(record) ||
        (body->error_type != XR_XIR_NEVER && !json_codec_enum(module->types, body->error_type, "ParseError")) ||
        (!ordinary && !instance) ||
        identity->native_callable || identity->capture_owner || identity->promises)
        return UINT32_MAX;
    uint32_t parameter = record - XR_XIR_TYPE_PARAMETER_BASE;
    if (parameter >= generic->parameter_count || !generic->constraints ||
        xr_xir_binder_kind(generic, parameter) != XR_XIR_BINDER_TYPE ||
        generic->constraints[parameter].markers != XR_XIR_CONSTRAINT_JSON_DECODABLE ||
        generic->constraints[parameter].interface_count) return UINT32_MAX;
    return parameter;
}

/* What the last instruction returns, when only releases stand between the
 * two. NULL for any other end. */
static const XrXirInstruction *json_codec_returned(const XrXirFunction *body) {
    if (!body->instructions || body->instruction_count < 2) return NULL;
    const XrXirInstruction *exit = &body->instructions[body->instruction_count - 1], *value = exit - 1;
    while (value > body->instructions && value->op == XR_XIR_RELEASE) --value;
    return exit->op == XR_XIR_RETURN &&
        exit->args[0] == body->parameter_count + (uint32_t)(value - body->instructions) ? value : NULL;
}

XR_FUNC bool xir_json_rest_forwarder_body(const XrXirModule *module, uint32_t forwarder) {
    if (xir_json_rest_forwarder_parameter(module, forwarder) == UINT32_MAX ||
        xir_json_rest_provider(module, forwarder) == UINT32_MAX) return false;
    const XrXirFunction *body = &module->functions[forwarder];
    const XrXirInstruction *selector = json_codec_returned(body);
    return selector && selector->op == XR_XIR_JSON_PARSE_WITH_REST && selector->type == body->result;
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
        identity->capture_owner || identity->capture_count || identity->test_role ||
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
        if (field->flags & XR_XIR_FIELD_MUTABLE) {
            XrXirType element = xr_xir_nullable_element(module->types, field->type);
            XrXirType field_type = element ? element : field->type;
            if (xr_xir_json_string_map_type(module->types, field_type, XR_XIR_F64) ||
                xr_xir_json_string_map_type(module->types, field_type, XR_XIR_BOOL))
                return XR_XIR_BAD_TYPE;
        }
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

static uint32_t json_forwarder_parameter(const XrXirModule *module, uint32_t forwarder, XrXirType type) {
    const XrXirGeneric *generic = &module->generics[forwarder];
    uint32_t result = (uint32_t)type;
    if (result < XR_XIR_TYPE_PARAMETER_BASE || result >= XR_XIR_TYPE_PARAMETER_LIMIT) return UINT32_MAX;
    uint32_t slot = result - XR_XIR_TYPE_PARAMETER_BASE;
    if (slot >= generic->parameter_count || xr_xir_binder_kind(generic, slot) != XR_XIR_BINDER_TYPE ||
        !generic->constraints || !(generic->constraints[slot].markers & XR_XIR_CONSTRAINT_JSON_DECODABLE))
        return UINT32_MAX;
    return slot;
}

XR_FUNC uint32_t xir_json_forwarder_result_parameter(const XrXirModule *module, uint32_t forwarder) {
    if (!module || !module->functions || !module->generics || forwarder >= module->function_count)
        return UINT32_MAX;
    return json_forwarder_parameter(module, forwarder, module->functions[forwarder].result);
}

static uint32_t json_class_forwarder_parameter(const XrXirModule *module, uint32_t forwarder, uint32_t slot) {
    if (slot == UINT32_MAX || !module->declarations || !module->declarations->functions) return UINT32_MAX;
    const XrXirConstraint *constraint = &module->generics[forwarder].constraints[slot];
    const XrXirFunctionIdentity *identity = &module->declarations->functions[forwarder];
    if (constraint->markers != XR_XIR_CONSTRAINT_JSON_DECODABLE || constraint->interface_count ||
        identity->nominal_owner || identity->capture_owner || identity->native_callable ||
        (identity->promises & (XR_XIR_FUNCTION_GENERATOR | XR_XIR_FUNCTION_REST))) return UINT32_MAX;
    return slot;
}

XR_FUNC uint32_t xir_json_class_forwarder_result_parameter(const XrXirModule *module, uint32_t forwarder) {
    return json_class_forwarder_parameter(module, forwarder, xir_json_forwarder_result_parameter(module, forwarder));
}

XR_FUNC uint32_t xir_json_class_materialized_parameter(const XrXirModule *module, uint32_t forwarder) {
    if (!module || !module->functions || !module->generics || forwarder >= module->function_count)
        return UINT32_MAX;
    const XrXirFunction *body = &module->functions[forwarder];
    if (!body->parameter_count || !body->parameters || body->parameters[0] != XR_XIR_JSON_VALUE ||
        body->error_type != XR_XIR_NEVER) return UINT32_MAX;
    XrXirType type = xr_xir_nullable_element(module->types, body->result);
    return json_class_forwarder_parameter(module, forwarder, json_forwarder_parameter(module, forwarder, type));
}

XR_FUNC bool xir_json_class_materialized_forwarder(const XrXirModule *module, uint32_t forwarder) {
    if (xir_json_class_materialized_parameter(module, forwarder) == UINT32_MAX) return false;
    const XrXirFunction *body = &module->functions[forwarder];
    const XrXirInstruction *decode = body->block_count == 1 ? json_codec_returned(body) : NULL;
    return decode && decode->op == XR_XIR_JSON_DECODE_VALUE && decode->type == body->result && decode->args[1] == 2 &&
        body->operands && decode->args[0] <= body->operand_count && body->operand_count - decode->args[0] >= 2 &&
        !body->operands[decode->args[0]];
}

XR_FUNC bool xir_json_forwarder_argument(const XrXirModule *module, uint32_t caller,
    const XrXirInstruction *call, uint32_t parameter, XrXirType *argument) {
    if (!module || !module->generics || caller >= module->function_count || !call || !argument ||
        call->immediate < 0 || (uint64_t)call->immediate >= module->function_count) return false;
    const XrXirGeneric *generic = &module->generics[caller];
    uint32_t first = call->type_arguments[0], count = call->type_arguments[1];
    if (parameter >= count || count != module->generics[call->immediate].parameter_count ||
        first > generic->argument_count || count > generic->argument_count - first || !generic->arguments)
        return false;
    *argument = generic->arguments[first + parameter];
    return true;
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

/* Follow the callee's result parameter through the actual argument vector.
 * Each function keeps its own ordinal and the owner's ParseError contract. */
XR_FUNC XrXirStatus xir_json_class_forwarder_prove(const XrXirCompileContext *context,
    const XrXirModule *module, const XrXirJsonCodecSite *site, uint32_t forwarder,
    XrCompileRequestControl *control) {
    if (!xir_compile_context_valid(context)) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status = xir_receive_poll(control);
    if (status != XR_XIR_OK) return status;
    if (!module || !site || site->caller >= module->function_count || forwarder == site->caller ||
        xir_json_class_forwarder_result_parameter(module, forwarder) == UINT32_MAX) return XR_XIR_UNSUPPORTED;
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
        if (!function->instructions) continue;
        for (uint32_t i = 0; i < function->instruction_count; ++i) {
            status = xir_receive_step(control, &progress);
            if (status != XR_XIR_OK) break;
            if (!work) { status = XR_XIR_BUDGET; break; }
            --work;
            const XrXirInstruction *op = &function->instructions[i];
            if (op->op != XR_XIR_INVOKE || op->type != function->result ||
                op->immediate < 0 || (uint64_t)op->immediate >= module->function_count) continue;
            uint32_t target = (uint32_t)op->immediate;
            uint32_t slot = xir_json_class_forwarder_result_parameter(module, target);
            XrXirType argument;
            if (!xir_json_forwarder_argument(module, current, op, slot, &argument) ||
                argument != function->result) continue;
            if (target == site->caller) { found = true; break; }
            if (seen[target] || declarations->functions[target].module != owner ||
                module->functions[target].error_type != error_type) continue;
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
        !module->declarations || !module->declarations->functions || !module->declarations->modules)
        return XR_XIR_UNSUPPORTED;
    XrXirType schema = xir_json_constructor_reader_schema(module->types, type);
    if (!schema) return XR_XIR_UNSUPPORTED;
    bool parser = target == site->caller;
    bool array = schema != type;
    bool materialized = array && xir_json_class_materialized_forwarder(module, target);
    bool rest = xir_json_rest_forwarder_parameter(module, target) != UINT32_MAX;
    if (rest && (schema != type || !xir_json_rest_forwarder_body(module, target))) return XR_XIR_UNSUPPORTED;
    uint32_t count, progress = 0;
    const XrXirJsonRecordReader *rows = xir_json_record_readers(construction, &count);
    for (uint32_t r = 0; r < count; ++r) {
        status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) return status;
        if (rows[r].result == schema && rows[r].function < module->function_count &&
            (parser || array || module->declarations->functions[target].module == rows[r].module) &&
            xir_json_record_reader_kind(module, &rows[r]) == (materialized ? XR_XIR_JSON_DECODE_VALUE :
                rest ? XR_XIR_JSON_PARSE_WITH_REST : XR_XIR_OP_COUNT) && xir_json_record_reader_owns_result(module, &rows[r])) {
            XrXirType result = module->functions[rows[r].function].result;
            XrXirType output = materialized ? xr_xir_nullable_element(module->types, result) :
                rest ? xir_json_with_rest_payload(module->types, result) : result;
            if (output == type)
                return parser || rest || materialized ? XR_XIR_OK :
                    xir_json_class_forwarder_prove(context, module, site, target, control);
        }
    }
    return XR_XIR_UNSUPPORTED;
}

static const struct {
    XrXirType scalar;
    uint32_t collection;
    const char *plain, *value, *nullable_value, *object, *nullable_object;
} json_exact_providers[XR_XIR_JSON_DECODE_EXACT_COUNT] = {
    {XR_XIR_I64, 0, "jsonDecodeIntegerValue", "jsonDecodeIntegerValueWithPolicy", "jsonDecodeNullableIntegerValue",
        "jsonDecodeIntegerObject", "jsonDecodeNullableIntegerObject"},
    {XR_XIR_F64, 0, "jsonDecodeFloatValue", "jsonDecodeFloatValueWithPolicy", "jsonDecodeNullableFloatValue",
        "jsonDecodeFloatObject", "jsonDecodeNullableFloatObject"},
    {XR_XIR_BOOL, 0, "jsonDecodeBoolValue", "jsonDecodeBoolValueWithPolicy", "jsonDecodeNullableBoolValue",
        "jsonDecodeBoolObject", "jsonDecodeNullableBoolObject"},
    {XR_XIR_STRING, 0, "jsonDecodeStringValue", "jsonDecodeStringValueWithPolicy", "jsonDecodeNullableStringValue",
        "jsonDecodeStringObject", "jsonDecodeNullableStringObject"},
    {XR_XIR_UNIT, XR_XIR_JSON_SPECIAL_READER_I64_ARRAY, NULL, "jsonDecodeIntegerArrayValue",
        "jsonDecodeNullableIntegerArrayValue", "jsonDecodeIntegerArrayObject", "jsonDecodeNullableIntegerArrayObject"},
    {XR_XIR_UNIT, XR_XIR_JSON_SPECIAL_READER_F64_ARRAY, NULL, "jsonDecodeFloatArrayValue",
        "jsonDecodeNullableFloatArrayValue", "jsonDecodeFloatArrayObject", "jsonDecodeNullableFloatArrayObject"},
    {XR_XIR_UNIT, XR_XIR_JSON_SPECIAL_READER_BOOL_ARRAY, NULL, "jsonDecodeBoolArrayValue",
        "jsonDecodeNullableBoolArrayValue", "jsonDecodeBoolArrayObject", "jsonDecodeNullableBoolArrayObject"},
    {XR_XIR_UNIT, XR_XIR_JSON_SPECIAL_READER_STRING_ARRAY, NULL, "jsonDecodeStringArrayValue",
        "jsonDecodeNullableStringArrayValue", "jsonDecodeStringArrayObject", "jsonDecodeNullableStringArrayObject"},
    {XR_XIR_UNIT, XR_XIR_JSON_SPECIAL_READER_I64_MAP, NULL, "jsonDecodeIntegerMapValue",
        "jsonDecodeNullableIntegerMapValue", "jsonDecodeIntegerMapObject", "jsonDecodeNullableIntegerMapObject"},
    {XR_XIR_UNIT, XR_XIR_JSON_SPECIAL_READER_STRING_MAP, NULL, "jsonDecodeStringMapValue",
        "jsonDecodeNullableStringMapValue", "jsonDecodeStringMapObject", "jsonDecodeNullableStringMapObject"},
    {XR_XIR_UNIT, XR_XIR_JSON_SPECIAL_READER_VALUE, NULL, "jsonDecodeValueIdentity",
        "jsonDecodeNullableValueIdentity", "jsonDecodeValueObject", "jsonDecodeNullableValueObject"},
    {XR_XIR_UNIT, XR_XIR_JSON_SPECIAL_READER_OBJECT, NULL, "jsonDecodeObjectValue",
        "jsonDecodeNullableObjectValue", "jsonDecodeObjectIdentity", "jsonDecodeNullableObjectIdentity"},
    {XR_XIR_UNIT, XR_XIR_JSON_SPECIAL_READER_VALUE_ARRAY, NULL, "jsonDecodeValueArrayValue",
        "jsonDecodeNullableValueArrayValue", "jsonDecodeValueArrayObject", "jsonDecodeNullableValueArrayObject"},
    {XR_XIR_UNIT, XR_XIR_JSON_SPECIAL_READER_BOOL_MAP, NULL, "jsonDecodeBoolMapValue",
        "jsonDecodeNullableBoolMapValue", "jsonDecodeBoolMapObject", "jsonDecodeNullableBoolMapObject"},
    {XR_XIR_UNIT, XR_XIR_JSON_SPECIAL_READER_F64_MAP, NULL, "jsonDecodeFloatMapValue",
        "jsonDecodeNullableFloatMapValue", "jsonDecodeFloatMapObject", "jsonDecodeNullableFloatMapObject"},
};

static bool json_exact_provider_matches(const XrXirTypes *types, uint32_t slot, XrXirType payload) {
    if (slot < XR_XIR_JSON_DECODE_SCALAR_COUNT) return payload == json_exact_providers[slot].scalar;
    return json_special_result_matches(types, json_exact_providers[slot].collection, payload);
}

XR_FUNC XrXirStatus xir_json_decode_exact_providers(const XrXirModule *module,
    const XrXirConstruction *construction, uint32_t caller, XrXirOp mode,
    XrXirJsonDecodeProviders *providers, XrCompileRequestControl *control) {
    const XrXirJsonCodecSite *site = xir_json_codec_site(construction);
    if (!module || !providers || !site || caller >= module->function_count ||
        !module->functions || !module->generics || !module->types ||
        !module->declarations || !module->declarations->functions || site->caller >= module->function_count ||
        (mode != XR_XIR_JSON_DECODE_SCALAR && !xr_xir_op_json_materialized_decode(mode))) return XR_XIR_BAD_STRUCTURE;
    const XrXirDeclarations *declarations = module->declarations;
    const uint32_t owner = declarations->functions[site->caller].module;
    if (!xr_xir_module_imports(declarations, declarations->functions[caller].module, owner))
        return XR_XIR_BAD_TYPE;
    bool with_policy = mode != XR_XIR_JSON_DECODE_SCALAR;
    bool from_object = mode == XR_XIR_JSON_DECODE_OBJECT;
    XrXirType policy = XR_XIR_UNIT;
    uint32_t arity = with_policy ? 2 : 1;
    if (with_policy) {
        XrXirStatus status = xir_json_decode_policy(module, construction, caller, &policy);
        if (status != XR_XIR_OK) return status;
    }

    for (uint32_t slot = 0; slot < XR_XIR_JSON_DECODE_EXACT_COUNT; ++slot) {
        providers->exact[slot] = UINT32_MAX;
        providers->nullable[slot] = UINT32_MAX;
    }
    uint32_t limit = with_policy ? XR_XIR_JSON_DECODE_EXACT_COUNT : XR_XIR_JSON_DECODE_SCALAR_COUNT;
    uint32_t progress = 0;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        XrXirStatus status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) return status;
        if (declarations->functions[f].module != owner) continue;
        const XrXirFunction *body = &module->functions[f];
        const XrXirLiteral name = {body->name, body->name_length};
        for (uint32_t slot = 0; slot < limit; ++slot) {
            const char *choice = from_object ? json_exact_providers[slot].object :
                with_policy ? json_exact_providers[slot].value : json_exact_providers[slot].plain;
            const char *nullable = from_object ? json_exact_providers[slot].nullable_object :
                with_policy ? json_exact_providers[slot].nullable_value : NULL;
            bool nested = nullable && json_codec_text(name, nullable);
            if (!nested && (!choice || !json_codec_text(name, choice))) continue;
            uint32_t *selected = nested ? &providers->nullable[slot] : &providers->exact[slot];
            if (*selected != UINT32_MAX || !json_codec_function(module, f, owner, nested ? nullable : choice) ||
                body->parameter_count != arity || !body->parameters ||
                (with_policy && body->parameters[1] != policy) ||
                body->error_type != XR_XIR_NEVER || module->generics[f].parameter_count) return XR_XIR_BAD_TYPE;
            XrXirType input = body->parameters[0];
            if (from_object ? !xr_xir_json_object_type(module->types, input) : input != XR_XIR_JSON_VALUE)
                return XR_XIR_BAD_TYPE;
            XrXirType payload = xr_xir_nullable_element(module->types, body->result);
            if (nested) payload = xr_xir_nullable_element(module->types, payload);
            if (!json_exact_provider_matches(module->types, slot, payload)) return XR_XIR_BAD_TYPE;
            *selected = f;
            break;
        }
    }
    /* Catalogs produced before Object adapters still supply nominal readers. */
    if (!from_object) {
        for (uint32_t slot = 0; slot < XR_XIR_JSON_DECODE_SCALAR_COUNT; ++slot)
            if (providers->exact[slot] == UINT32_MAX) return XR_XIR_UNSUPPORTED;
    }
    return XR_XIR_OK;
}

XR_FUNC uint32_t xir_json_decode_exact_provider(const XrXirTypes *types, XrXirType result, XrXirOp mode,
    const XrXirJsonDecodeProviders *providers) {
    XrXirType payload = xr_xir_nullable_element(types, result);
    XrXirType inner = xr_xir_op_json_materialized_decode(mode) ? xr_xir_nullable_element(types, payload) : XR_XIR_UNIT;
    const uint32_t *candidates = inner ? providers->nullable : providers->exact;
    if (inner) payload = inner;
    uint32_t limit = mode == XR_XIR_JSON_DECODE_SCALAR ? XR_XIR_JSON_DECODE_SCALAR_COUNT : XR_XIR_JSON_DECODE_EXACT_COUNT;
    for (uint32_t slot = 0; slot < limit; ++slot)
        if (candidates[slot] != UINT32_MAX && json_exact_provider_matches(types, slot, payload)) return candidates[slot];
    return UINT32_MAX;
}

XR_FUNC XrXirStatus xir_json_decode_exact_dispatch(const XrXirModule *module, const XrXirTypes *actual_types,
    const XrXirConstruction *construction, uint32_t caller, XrXirType result, XrXirOp mode, uint32_t *selected,
    XrCompileRequestControl *control) {
    XrXirJsonDecodeProviders providers;
    XrXirStatus status = xir_json_decode_exact_providers(module, construction, caller, mode, &providers, control);
    if (status != XR_XIR_OK) return status;
    *selected = xir_json_decode_exact_provider(actual_types, result, mode, &providers);
    return *selected == UINT32_MAX ? XR_XIR_UNSUPPORTED : XR_XIR_OK;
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

XR_FUNC bool xir_json_scalar_array_reader_owns_result(const XrXirModule *module,
    const XrXirJsonCodecSite *site, const XrXirJsonRecordReader *reader) {
    return reader->module == module->declarations->functions[site->caller].module &&
        reader->function < module->function_count && module->functions[reader->function].result == reader->result &&
        xir_json_codec_array_payload(module->types, reader->result);
}

XR_FUNC bool xir_json_scalar_array_decoder_owns_result(const XrXirModule *module,
    const XrXirJsonCodecSite *site, const XrXirJsonRecordReader *reader) {
    return reader->module == module->declarations->functions[site->caller].module &&
        reader->function < module->function_count && xir_json_codec_array_payload(module->types, reader->result) &&
        xr_xir_nullable_element(module->types, module->functions[reader->function].result) == reader->result;
}

XR_FUNC XrXirType xir_json_nullable_record_payload(const XrXirTypes *types, XrXirType result) {
    XrXirType payload = xr_xir_nullable_element(types, result);
    return xr_xir_type_is_struct(types, payload) ? payload : XR_XIR_UNIT;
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

XR_FUNC XrXirOp xir_json_record_reader_kind(const XrXirModule *module, const XrXirJsonRecordReader *row) {
    if (row->function >= module->function_count) return XR_XIR_OP_COUNT;
    const XrXirFunction *body = &module->functions[row->function];
    if (body->parameter_count != 2 || !body->parameters) return XR_XIR_OP_COUNT;
    if (body->parameters[0] == XR_XIR_JSON_VALUE) return XR_XIR_JSON_DECODE_VALUE;
    if (xr_xir_json_object_type(module->types, body->parameters[0])) return XR_XIR_JSON_DECODE_OBJECT;
    if (body->parameters[0] == XR_XIR_STRING && body->error_type == XR_XIR_NEVER &&
        xir_json_with_rest_payload(module->types, body->result) == row->result && row->result != XR_XIR_UNIT)
        return XR_XIR_JSON_PARSE_WITH_REST;
    return XR_XIR_OP_COUNT;
}

XR_FUNC XrXirStatus xir_json_rest_dispatch(const XrXirModule *module, const XrXirTypes *types,
    const XrXirConstruction *construction, uint32_t caller, XrXirType result, uint32_t *selected,
    XrCompileRequestControl *control) {
    if (xir_json_rest_provider(module, caller) == UINT32_MAX) return XR_XIR_BAD_TYPE;
    XrXirType policy;
    XrXirStatus status = xir_json_decode_policy(module, construction, caller, &policy);
    if (status != XR_XIR_OK) return status;
    XrXirType payload = xir_json_with_rest_payload(types, result);
    if (!xr_xir_type_is_struct(types, payload) && !xr_xir_type_is_class(types, payload)) return XR_XIR_UNSUPPORTED;
    uint32_t count, progress = 0, found = UINT32_MAX;
    const XrXirJsonRecordReader *rows = xir_json_record_readers(construction, &count);
    for (uint32_t i = 0; i < count; ++i) {
        status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) return status;
        const XrXirJsonRecordReader *row = &rows[i];
        if (row->result != payload || xir_json_record_reader_kind(module, row) != XR_XIR_JSON_PARSE_WITH_REST ||
            !xir_json_record_reader_owns_result(module, row)) continue;
        const XrXirFunction *body = &module->functions[row->function];
        if (found != UINT32_MAX || body->result != result || body->parameters[1] != policy)
            return XR_XIR_BAD_STRUCTURE;
        found = row->function;
    }
    if (found == UINT32_MAX) return XR_XIR_UNSUPPORTED;
    *selected = found;
    return XR_XIR_OK;
}

XR_FUNC XrXirStatus xir_json_materialized_dispatch(const XrXirModule *module, const XrXirTypes *actual_types,
    const XrXirConstruction *construction, uint32_t caller, XrXirOp kind, XrXirType result, uint32_t *selected,
    XrCompileRequestControl *control) {
    if (!xr_xir_op_json_materialized_decode(kind)) return XR_XIR_BAD_STRUCTURE;
    XrXirType policy;
    XrXirStatus status = xir_json_decode_policy(module, construction, caller, &policy);
    if (status != XR_XIR_OK) return status;
    XrXirType payload = xr_xir_nullable_element(actual_types, result);
    XrXirType nullable = xir_json_nullable_record_payload(actual_types, payload);
    XrXirType map_element = xir_json_record_map_element(actual_types, xir_json_record_map_payload(actual_types, payload));
    XrXirType element = kind == XR_XIR_JSON_DECODE_VALUE ? xir_json_class_array_element(actual_types, payload) : XR_XIR_UNIT;
    XrXirType schema = nullable ? nullable : map_element ? map_element : element ? element : payload;
    bool scalar_array = xir_json_codec_array_payload(actual_types, payload) != XR_XIR_UNIT;
    if (!scalar_array && !element && !xr_xir_type_is_struct(actual_types, schema))
        return xir_json_decode_exact_dispatch(module, actual_types, construction, caller, result, kind, selected, control);
    if (xr_xir_type_span(actual_types, schema)) return XR_XIR_UNSUPPORTED;
    uint32_t count, progress = 0;
    const XrXirJsonRecordReader *rows = xir_json_record_readers(construction, &count);
    const XrXirJsonCodecSite *site = xir_json_codec_site(construction);
    uint32_t found = UINT32_MAX;
    for (uint32_t i = 0; i < count; ++i) {
        status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) return status;
        const XrXirJsonRecordReader *row = &rows[i];
        if (row->result != schema || xir_json_record_reader_kind(module, row) != kind ||
            !(scalar_array ? xir_json_scalar_array_decoder_owns_result(module, site, row) :
                xir_json_record_reader_owns_result(module, row))) continue;
        const XrXirFunction *body = &module->functions[row->function];
        if (xr_xir_nullable_element(module->types, body->result) != payload) continue;
        if (found != UINT32_MAX || body->parameters[1] != policy || body->error_type != XR_XIR_NEVER)
            return XR_XIR_BAD_STRUCTURE;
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
    XrXirType payload = xir_json_nullable_record_payload(actual_types, result);
    if (!payload) payload = xir_json_lexical_record_array_element(actual_types, result);
    if (!payload) payload = xir_json_record_map_element(actual_types, xir_json_record_map_payload(actual_types, result));
    XrXirType schema = payload ? payload : result;
    bool scalar_tree = xir_json_codec_array_payload(actual_types, result) != XR_XIR_UNIT;
    if ((!scalar_tree && !xr_xir_type_is_struct(actual_types, schema) && !xr_xir_type_is_class(actual_types, schema)) ||
        module->functions[caller].instructions[instruction].args[1] != 2) return XR_XIR_UNSUPPORTED;
    uint32_t count, reader = UINT32_MAX;
    const XrXirJsonRecordReader *rows = xir_json_record_readers(construction, &count);
    for (uint32_t i = 0; i < count; ++i) {
        if (rows[i].result != schema || rows[i].function >= module->function_count ||
            module->functions[rows[i].function].result != result ||
            xir_json_record_reader_kind(module, &rows[i]) != XR_XIR_OP_COUNT ||
            !(scalar_tree ? xir_json_scalar_array_reader_owns_result(module, site, &rows[i]) :
                xir_json_record_reader_owns_result(module, &rows[i]))) continue;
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

static bool json_record_reader_scan_input(const XrXirModule *module, const XrXirJsonCodecSite *site,
    const XrXirFunction *body, uint32_t block, uint32_t text) {
    if (block >= body->block_count) return false;
    const XrXirBlock *entry = &body->blocks[block];
    if ((!block && entry->first) || !entry->count || entry->first > body->instruction_count ||
        entry->count > body->instruction_count - entry->first) return false;
    const XrXirInstruction *op = &body->instructions[entry->first + entry->count - 1];
    const uint32_t parser_module = module->declarations->functions[site->caller].module;
    if (op->op != XR_XIR_INVOKE || op->immediate < 0 || (uint64_t)op->immediate >= module->function_count ||
        op->type_arguments[0] || op->type_arguments[1] || op->args[1] != 4 || !body->operands ||
        op->args[0] > body->operand_count || body->operand_count - op->args[0] < 4 ||
        body->operands[op->args[0]] != text || body->operands[op->args[0] + 3] != 1 ||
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

static bool json_record_reader_scan(const XrXirModule *module, const XrXirJsonCodecSite *site,
    const XrXirFunction *body, uint32_t block) {
    return json_record_reader_scan_input(module, site, body, block, 0);
}

static bool json_rest_reader_call(const XrXirModule *module, const XrXirFunction *body,
    const XrXirInstruction *call, uint32_t owner, const char *name, uint32_t arguments) {
    return call->op == XR_XIR_CALL && call->immediate >= 0 && (uint64_t)call->immediate < module->function_count &&
        !call->type_arguments[0] && !call->type_arguments[1] && call->args[1] == arguments && body->operands &&
        call->args[0] <= body->operand_count && arguments <= body->operand_count - call->args[0] &&
        json_codec_function(module, (uint32_t)call->immediate, owner, name) &&
        module->functions[call->immediate].error_type == XR_XIR_NEVER;
}

static bool json_rest_reader_scan(const XrXirModule *module, const XrXirFunction *body, uint32_t owner) {
    if (body->blocks[0].first || body->blocks[0].count < 3 || body->instruction_count < 3) return false;
    const XrXirInstruction *bytes = &body->instructions[0], *index = &body->instructions[1];
    return bytes->op == XR_XIR_STRING_COPY_BYTES && !bytes->args[0] &&
        xr_xir_array_element(module->types, bytes->type) == XR_XIR_U8 &&
        json_rest_reader_call(module, body, index, owner, "jsonParseRestIndex", 1) &&
        body->operands[index->args[0]] == body->parameter_count && xr_xir_array_element(module->types, index->type) == XR_XIR_I64;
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

typedef struct JsonClassReaderValue {
    uint32_t id, first;
} JsonClassReaderValue;

typedef struct JsonClassReaderRegion {
    uint32_t first_block, return_block, result, calls, fields;
} JsonClassReaderRegion;

typedef struct JsonClassReaderBlock {
    uint32_t join, screening;
    uint8_t incoming;
} JsonClassReaderBlock;

static const XrXirInstruction *json_class_reader_value(const XrXirFunction *body, uint32_t id, uint32_t before) {
    if (id < body->parameter_count) return NULL;
    uint32_t index = id - body->parameter_count;
    return index < before && index < body->instruction_count ? &body->instructions[index] : NULL;
}

static const XrXirInstruction *json_class_reader_end(const XrXirFunction *body, uint32_t block) {
    if (block >= body->block_count) return NULL;
    const XrXirBlock *row = &body->blocks[block];
    if (!row->count || row->first > body->instruction_count ||
        row->count > body->instruction_count - row->first) return NULL;
    return &body->instructions[row->first + row->count - 1];
}

static uint32_t json_class_reader_block(const XrXirFunction *body, uint32_t point) {
    uint32_t lo = 0, hi = body->block_count;
    while (lo + 1 < hi) {
        uint32_t middle = lo + (hi - lo) / 2;
        if (body->blocks[middle].first <= point) lo = middle;
        else hi = middle;
    }
    return lo;
}

/* The materializer must use the same null test that guarded the authenticated
 * lexical scanner for this field during the earlier screening pass. */
static uint32_t json_class_reader_null_guard(const XrXirModule *module, const XrXirFunction *body,
    uint32_t scanner, uint32_t absent, uint32_t condition) {
    uint32_t first = body->blocks[absent].first;
    const XrXirInstruction *test = json_class_reader_value(body, condition, first);
    if (!test || test->op != XR_XIR_EQUAL || test->type != XR_XIR_BOOL) return 0;
    uint32_t point = condition - body->parameter_count;
    const XrXirInstruction *literal = json_class_reader_value(body, test->args[1], point);
    const XrXirInstruction *token = json_class_reader_value(body, test->args[0], point);
    const XrXirDeclarations *declarations = module->declarations;
    if (!literal || literal->op != XR_XIR_CONST_STRING || literal->immediate < 0 ||
        (uint64_t)literal->immediate >= declarations->literal_count || !declarations->literals ||
        !json_codec_text(declarations->literals[literal->immediate], "null") ||
        !token || token->op != XR_XIR_ARRAY_GET || token->type != XR_XIR_STRING) return 0;
    uint32_t tested = json_class_reader_block(body, point);
    const XrXirInstruction *screen = json_class_reader_end(body, tested);
    if (!tested || !screen || screen->op != XR_XIR_BRANCH || screen->args[0] != condition ||
        screen->targets[1] <= tested || screen->targets[1] >= absent ||
        screen->targets[0] <= screen->targets[1] || screen->targets[0] > absent) return 0;
    const XrXirInstruction *read = json_class_reader_end(body, screen->targets[1]);
    return read && read->op == XR_XIR_INVOKE && read->immediate == scanner && read->args[1] == 4 &&
        read->args[0] < body->operand_count && body->operands &&
        body->operands[read->args[0]] == test->args[0] ? tested : 0;
}

/* Only a normal Some edge may claim the new object. The absent edge supplies
 * None, and all constructors in the present block belong to that payload. */
static XrXirStatus json_class_reader_optional(const XrXirModule *module, const XrXirFunction *body,
    uint32_t block, uint32_t index, JsonClassReaderValue *ready, uint32_t count, JsonClassReaderBlock *blocks) {
    const XrXirInstruction *op = &body->instructions[index];
    if (block < 2 || !count || op->args[1] != 4 || op->args[0] > body->operand_count ||
        op->args[1] > body->operand_count - op->args[0] || !body->operands) return XR_XIR_BAD_TYPE;
    const uint32_t *edges = &body->operands[op->args[0]];
    uint32_t absent = edges[0], present = block - 1;
    if (absent >= present || edges[2] != present || blocks[absent].join) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *guard = json_class_reader_end(body, absent);
    const XrXirInstruction *jump = json_class_reader_end(body, present);
    if (!guard || guard->op != XR_XIR_BRANCH || guard->targets[0] != block || guard->targets[1] != absent + 1 ||
        !jump || jump->op != XR_XIR_JUMP || jump->targets[0] != block)
        return XR_XIR_BAD_TYPE;

    uint32_t from = body->blocks[absent + 1].first, join = body->blocks[block].first;
    const XrXirInstruction *none = json_class_reader_value(body, edges[1], from);
    const XrXirInstruction *some = json_class_reader_value(body, edges[3], join);
    JsonClassReaderValue payload = ready[count - 1];
    if (!none || none->op != XR_XIR_NULLABLE_NONE || none->type != op->type ||
        edges[1] - body->parameter_count < body->blocks[absent].first ||
        !some || some->op != XR_XIR_NULLABLE_SOME || some->type != op->type ||
        edges[3] - body->parameter_count < body->blocks[present].first ||
        some->args[0] != payload.id || payload.first < from ||
        (count > 1 && ready[count - 2].id - body->parameter_count >= from)) return XR_XIR_BAD_TYPE;
    const XrXirInstruction *value = json_class_reader_value(body, payload.id, edges[3] - body->parameter_count);
    if (!value || value->type != xr_xir_nullable_element(module->types, op->type)) return XR_XIR_BAD_TYPE;
    blocks[absent].join = block;
    ready[count - 1].id = index + body->parameter_count;
    return XR_XIR_OK;
}

/* Match ready objects in the reverse of declaration order. Constructor
 * formal order can differ, so use the checked field/name correspondence. */
static XrXirStatus json_class_reader_children(const XrXirModule *module, const XrXirFunction *body,
    uint32_t index, const uint32_t *fields, JsonClassReaderValue *ready, uint32_t *count,
    XrCompileRequestControl *control) {
    const XrXirInstruction *call = &body->instructions[index];
    const XrXirFunction *constructor = &module->functions[call->immediate];
    if (call->args[1] != constructor->parameter_count || call->args[0] > body->operand_count ||
        call->args[1] > body->operand_count - call->args[0] || (call->args[1] && !body->operands))
        return XR_XIR_BAD_STRUCTURE;
    uint32_t progress = 0, first = index;
    for (uint32_t f = constructor->parameter_count; f > 0; --f) {
        XrXirStatus status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) return status;
        uint32_t p = fields[f - 1];
        XrXirType child = constructor->parameters[p];
        if (!xr_xir_type_is_class(module->types, child) &&
            !xr_xir_type_is_class(module->types, xr_xir_nullable_element(module->types, child))) continue;
        uint32_t id = body->operands[call->args[0] + p];
        const XrXirInstruction *value = json_class_reader_value(body, id, index);
        if (!*count || ready[*count - 1].id != id || !value || value->type != child) return XR_XIR_BAD_TYPE;
        uint32_t subtree = ready[--*count].first;
        if (subtree < first) first = subtree;
    }
    ready[(*count)++] = (JsonClassReaderValue){index + body->parameter_count, first};
    return XR_XIR_OK;
}

static XrXirStatus json_class_reader_predecessor(void *opaque, const XirInstructionFlowEdge *edge) {
    JsonClassReaderBlock *blocks = opaque;
    uint8_t *incoming = &blocks[edge->target_block].incoming;
    if (*incoming < 3) ++*incoming;
    return XR_XIR_OK;
}

static bool json_class_reader_error_exit(const XrXirFunction *body, uint32_t block,
    const XrXirInstruction *invoke) {
    uint32_t error = invoke->targets[1];
    if (error >= body->block_count) return false;
    const XrXirBlock *landing = &body->blocks[error];
    const XrXirInstruction *exit = json_class_reader_end(body, error);
    if (!exit || exit->op != XR_XIR_THROW || landing->count != 2 ||
        exit->args[0] != landing->first + body->parameter_count) return false;
    const XrXirInstruction *value = &body->instructions[landing->first];
    return value->op == XR_XIR_INVOKE_ERROR && value->type == XR_XIR_ERROR &&
        value->immediate == body->blocks[block].first + body->blocks[block].count - 1;
}

/* Staging lifts an inner null decision across each enclosing absence edge.
 * The skipped parent supplies true and the supplied parent keeps the decision. */
static bool json_class_reader_lift(const XrXirFunction *body, const JsonClassReaderBlock *blocks,
    uint32_t screening, uint32_t *condition, uint32_t *before) {
    const XrXirInstruction *phi = json_class_reader_value(body, *condition, *before);
    if (!phi || phi->op != XR_XIR_PHI || phi->type != XR_XIR_BOOL || phi->args[1] != 4 ||
        phi->args[0] > body->operand_count || phi->args[1] > body->operand_count - phi->args[0] ||
        !body->operands) return false;
    uint32_t point = *condition - body->parameter_count;
    uint32_t join = json_class_reader_block(body, point);
    if (join < 2 || blocks[join].incoming != 2) return false;
    uint32_t supplied = join - 2, omitted = join - 1;
    const uint32_t *arms = &body->operands[phi->args[0]];
    const XrXirInstruction *guard = json_class_reader_end(body, screening);
    const XrXirInstruction *yes = json_class_reader_end(body, supplied);
    const XrXirInstruction *no = json_class_reader_end(body, omitted);
    if (arms[0] != supplied || arms[2] != omitted || blocks[omitted].incoming != 1 ||
        !guard || guard->op != XR_XIR_BRANCH || guard->targets[0] != omitted || guard->targets[1] > supplied ||
        !yes || yes->op != XR_XIR_JUMP || yes->targets[0] != join ||
        !no || no->op != XR_XIR_JUMP || no->targets[0] != join) return false;
    const XrXirInstruction *missing = json_class_reader_value(body, arms[3], body->blocks[join].first);
    if (!missing || missing->op != XR_XIR_CONST_BOOL || missing->type != XR_XIR_BOOL || missing->immediate != 1 ||
        arms[3] - body->parameter_count < body->blocks[omitted].first) return false;
    const XrXirInstruction *selected = json_class_reader_value(body, arms[1], body->blocks[omitted].first);
    if (!selected || selected->type != XR_XIR_BOOL ||
        arms[1] - body->parameter_count < body->blocks[guard->targets[1]].first) return false;
    *condition = arms[1];
    *before = point;
    return true;
}

static XrXirStatus json_class_reader_validate_guard(const XrXirModule *module, const XrXirFunction *body,
    uint32_t scanner, JsonClassReaderBlock *blocks, uint32_t current, const uint32_t *active,
    uint32_t depth, uint32_t *budget, XrCompileRequestControl *control) {
    uint32_t condition = json_class_reader_end(body, current)->args[0], before = body->blocks[current].first;
    uint32_t progress = 0;
    for (uint32_t i = 0; i < depth; ++i) {
        XrXirStatus status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) return status;
        if (!*budget) return XR_XIR_BUDGET;
        --*budget;
        if (!json_class_reader_lift(body, blocks, blocks[active[i]].screening, &condition, &before))
            return XR_XIR_BAD_TYPE;
    }
    if (!json_class_reader_value(body, condition, before)) return XR_XIR_BAD_TYPE;
    blocks[current].screening = json_class_reader_null_guard(module, body, scanner, current, condition);
    return blocks[current].screening ? XR_XIR_OK : XR_XIR_BAD_TYPE;
}

/* Once construction begins, nested choice intervals must close in order.
 * Every internal entry is a proved arm or the next construction block. */
static XrXirStatus json_class_reader_region(const XrXirCompileContext *context, const XrXirModule *module,
    const XrXirFunction *body, const JsonClassReaderRegion *region, uint32_t scanner,
    JsonClassReaderBlock *blocks, uint32_t *active, XrCompileRequestControl *control) {
    uint32_t first = region->first_block, last = region->return_block, progress = 0, next = 0;
    for (uint32_t b = 0; b < body->block_count; ++b) {
        XrXirStatus status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) return status;
        if (blocks[b].join && b < first) first = b;
        const XrXirBlock *block = &body->blocks[b];
        const XrXirInstruction *end = json_class_reader_end(body, b);
        if (!end || block->first != next || block->unwind ||
            (end->op == XR_XIR_INVOKE && !json_class_reader_error_exit(body, b, end))) return XR_XIR_BAD_TYPE;
        next = block->first + block->count;
        status = xr_xir_instruction_flow_visit(body, next - 1, b,
            XIR_INSTRUCTION_FLOW_TARGET, json_class_reader_predecessor, blocks);
        if (status != XR_XIR_OK) return status;
    }
    if (next != body->instruction_count) return XR_XIR_BAD_STRUCTURE;
    uint32_t depth = 0, budget = context->limits.instructions;
    for (uint32_t b = first; b <= last; ++b) {
        XrXirStatus status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) return status;
        bool merged = depth && blocks[active[depth - 1]].join == b;
        if (merged) --depth;
        if (b > first && blocks[b].incoming != (merged ? 2 : 1)) return XR_XIR_BAD_TYPE;
        if (blocks[b].join) {
            if (depth >= region->calls || (depth && blocks[b].join >= blocks[active[depth - 1]].join))
                return XR_XIR_BAD_TYPE;
            status = json_class_reader_validate_guard(module, body, scanner, blocks, b, active, depth, &budget, control);
            if (status != XR_XIR_OK) return status;
            active[depth++] = b;
        } else if (b < last) {
            const XrXirInstruction *end = json_class_reader_end(body, b);
            if (end->op != XR_XIR_JUMP || end->targets[0] != b + 1) return XR_XIR_BAD_TYPE;
        }
    }
    return depth ? XR_XIR_BAD_TYPE : XR_XIR_OK;
}

static XrXirStatus json_class_reader_nested(const XrXirCompileContext *context,
    const XrXirProofContext *proof, const XrXirConstruction *construction, XrXirType type,
    const JsonClassReaderRegion *region, XrCompileRequestControl *control) {
    const XrXirModule *module = proof->module;
    const XrXirFunction *body = &module->functions[proof->owner.declaration];
    XrXirStatus status = XR_XIR_OK;
    JsonClassReaderValue *ready = xir_compile_calloc(context, region->calls, sizeof(*ready), &status);
    uint32_t *parameters = xir_compile_calloc(context, region->fields, sizeof(*parameters), &status);
    uint8_t *constructed = xir_compile_calloc(context, module->types->count, sizeof(*constructed), &status);
    bool conditional = region->first_block != region->return_block;
    JsonClassReaderBlock *blocks = conditional ?
        xir_compile_calloc(context, body->block_count, sizeof(*blocks), &status) : NULL;
    uint32_t *active = conditional ? xir_compile_calloc(context, region->calls, sizeof(*active), &status) : NULL;
    uint32_t scanner = (uint32_t)json_class_reader_end(body, 0)->immediate;
    uint32_t progress = 0, count = 0, next = body->blocks[region->first_block].first;
    for (uint32_t b = region->first_block; status == XR_XIR_OK && b <= region->return_block; ++b) {
        const XrXirBlock *block = &body->blocks[b];
        if (!json_class_reader_end(body, b) || block->first != next || block->first > region->result) {
            status = XR_XIR_BAD_STRUCTURE;
            break;
        }
        next = block->first + block->count;
        for (uint32_t i = block->first; status == XR_XIR_OK && i - block->first < block->count; ++i) {
            status = xir_receive_step(control, &progress);
            if (status != XR_XIR_OK) break;
            const XrXirInstruction *op = &body->instructions[i];
            if (op->op == XR_XIR_PHI && blocks &&
                xr_xir_type_is_class(module->types, xr_xir_nullable_element(module->types, op->type))) {
                status = json_class_reader_optional(module, body, b, i, ready, count, blocks);
            } else if (json_class_reader_constructor(module, op)) {
                if (count >= region->calls) { status = XR_XIR_BAD_STRUCTURE; break; }
                status = json_class_constructor_prove(context, proof, construction, op->type,
                    (uint32_t)op->immediate, parameters, control);
                if (status == XR_XIR_OK)
                    status = json_class_reader_children(module, body, i, parameters, ready, &count, control);
                if (status == XR_XIR_OK) constructed[(uint32_t)op->type - XR_XIR_CONSTRUCTED_TYPE_BASE] = 1;
            }
        }
    }
    if (status == XR_XIR_OK && (count != 1 || ready[0].id != region->result + body->parameter_count))
        status = XR_XIR_BAD_TYPE;
    if (status == XR_XIR_OK && conditional)
        status = json_class_reader_region(context, module, body, region, scanner, blocks, active, control);
    if (status == XR_XIR_OK) {
        JsonClassReaderSchema schema = {type, constructed, module->types->count};
        status = xir_compile_json_constructor_schema(context, proof, type, json_class_reader_schema, &schema, control);
    }
    xr_compile_resources_free(active);
    xr_compile_resources_free(blocks);
    xr_compile_resources_free(constructed);
    xr_compile_resources_free(parameters);
    xr_compile_resources_free(ready);
    return status;
}

static XrXirStatus json_class_reader_result(const XrXirCompileContext *context,
    const XrXirProofContext *proof, const XrXirConstruction *construction,
    XrXirType type, uint32_t result, XrCompileRequestControl *control) {
    const XrXirModule *module = proof->module;
    const XrXirFunction *body = &module->functions[proof->owner.declaration];
    const XrXirInstruction *root = &body->instructions[result];
    if (root->op != XR_XIR_CALL || root->type != type || !json_class_reader_constructor(module, root))
        return XR_XIR_BAD_TYPE;

    uint32_t returned = json_class_reader_block(body, result);
    const XrXirBlock *terminal = &body->blocks[returned];
    if (!returned || terminal->first > result || result - terminal->first >= terminal->count ||
        terminal->count - (result - terminal->first) != 2) return XR_XIR_BAD_TYPE;

    JsonClassReaderRegion region = {.return_block=returned,.result=result};
    uint32_t progress = 0;
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        XrXirStatus status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) return status;
        const XrXirInstruction *op = &body->instructions[i];
        if (!json_class_reader_constructor(module, op)) continue;
        if (i > result || op->op != XR_XIR_CALL) return XR_XIR_BAD_TYPE;
        if (!region.calls++) region.first_block = json_class_reader_block(body, i);
        uint32_t parameters = module->functions[op->immediate].parameter_count;
        if (parameters > region.fields) region.fields = parameters;
    }
    if (region.calls > 1) {
        if (!region.first_block || terminal->unwind) return XR_XIR_BAD_TYPE;
        return json_class_reader_nested(context, proof, construction, type, &region, control);
    }

    XrXirStatus status = xir_json_class_constructor_prove(context, proof, construction, type,
        (uint32_t)root->immediate, control);
    JsonClassReaderSchema schema = {.root=type};
    return status == XR_XIR_OK ?
        xir_compile_json_constructor_schema(context, proof, type, json_class_reader_schema, &schema, control) : status;
}

static const XrXirInstruction *json_object_reader_present(const XrXirFunction *body, uint32_t result,
    XrXirType optional) {
    const XrXirInstruction *output = &body->instructions[result];
    if (output->type != optional || output->op != XR_XIR_PHI || !body->operands ||
        output->args[0] > body->operand_count || body->operand_count - output->args[0] < 4 || output->args[1] != 4)
        return NULL;
    const XrXirInstruction *present = NULL;
    bool none = false;
    for (uint32_t i = 1; i < 4; i += 2) {
        uint32_t id = body->operands[output->args[0] + i];
        const XrXirInstruction *input = json_class_reader_value(body, id, result);
        if (!input || input->type != optional) return NULL;
        if (input->op == XR_XIR_NULLABLE_NONE && !none) none = true;
        else if (input->op == XR_XIR_NULLABLE_SOME && !present) {
            present = json_class_reader_value(body, input->args[0], id - body->parameter_count);
            if (!present) return NULL;
        } else return NULL;
    }
    return none ? present : NULL;
}

static bool json_object_reader_return(const XrXirTypes *types, const XrXirFunction *body,
    uint32_t result, XrXirType schema) {
    const XrXirInstruction *present = json_object_reader_present(body, result, body->result);
    if (!present) return false;
    XrXirType payload = xr_xir_nullable_element(types, body->result);
    if (payload != schema)
        present = json_object_reader_present(body, (uint32_t)(present - body->instructions), payload);
    return present && present->op == XR_XIR_STRUCT_NEW && present->type == schema;
}

/* The null-document probe goes straight to None. The other edge scans the
 * original text with the original policy before producing the named record. */
static bool json_nullable_record_reader_return(const XrXirModule *module, const XrXirJsonCodecSite *site,
    const XrXirFunction *body, uint32_t result, XrXirType schema) {
    if (body->blocks[0].first || body->blocks[0].count != 3 || body->instruction_count < 4) return false;
    const XrXirInstruction *probe = &body->instructions[0], *none = probe + 1, *guard = none + 1;
    uint32_t parser_module = module->declarations->functions[site->caller].module;
    uint32_t parameter_count = body->parameter_count;
    if (probe->op != XR_XIR_CALL || probe->immediate < 0 || (uint64_t)probe->immediate >= module->function_count ||
        probe->type != XR_XIR_BOOL || probe->type_arguments[0] || probe->type_arguments[1] ||
        probe->args[1] != 1 || !body->operands || probe->args[0] >= body->operand_count ||
        body->operands[probe->args[0]] || !json_codec_reader(module, (uint32_t)probe->immediate,
            parser_module, XR_XIR_BOOL, XR_XIR_NEVER, "jsonIsNullDocument") ||
        none->op != XR_XIR_NULLABLE_NONE || none->type != body->result || guard->op != XR_XIR_BRANCH ||
        guard->args[0] != parameter_count || guard->targets[1] != 1 ||
        !json_record_reader_scan(module, site, body, guard->targets[1])) return false;

    const XrXirInstruction *phi = &body->instructions[result];
    uint32_t join = json_class_reader_block(body, result);
    if (join >= body->block_count || join != guard->targets[0] || body->blocks[join].first != result ||
        phi->op != XR_XIR_PHI ||
        phi->type != body->result || phi->args[1] != 4 || phi->args[0] > body->operand_count ||
        body->operand_count - phi->args[0] < 4) return false;
    const uint32_t *incoming = body->operands + phi->args[0];
    uint32_t provided = incoming[2], some_id = incoming[3];
    if (incoming[0] || incoming[1] != parameter_count + 1 || provided < guard->targets[1] || provided >= join ||
        body->blocks[provided].count < 3)
        return false;
    const XrXirInstruction *end = json_class_reader_end(body, provided);
    const XrXirInstruction *some = json_class_reader_value(body, some_id, result);
    if (!end || end->op != XR_XIR_JUMP || end->targets[0] != join || !some || some != end - 1 ||
        some->op != XR_XIR_NULLABLE_SOME || some->type != body->result) return false;
    const XrXirInstruction *record = json_class_reader_value(body, some->args[0], some_id - parameter_count);
    return record && record == some - 1 && record->op == XR_XIR_STRUCT_NEW && record->type == schema;
}

#include "xxir_json_record_array_verify.inc.c"
#include "xxir_json_scalar_array_verify.inc.c"
#include "xxir_json_scalar_array_decode_verify.inc.c"
#include "xxir_json_class_array_decode_verify.inc.c"
#include "xxir_json_record_map_decode_verify.inc.c"

static bool json_rest_reader_array_cursor(const XrXirTypes *types, const XrXirFunction *body,
    const XrXirInstruction *selected, uint32_t vector) {
    uint32_t point = (uint32_t)(selected - body->instructions);
    uint32_t row = json_class_reader_block(body, point);
    if (!row || row >= body->block_count || body->blocks[row].first != point) return false;
    const XrXirInstruction *guard = json_array_reader_block(body, row - 1, 3);
    if (!guard) return false;
    uint32_t head = (uint32_t)(guard - body->instructions);
    const XrXirInstruction *length = json_class_reader_value(body, guard[1].args[1], head);
    const XrXirInstruction *store = json_class_reader_value(body, guard[0].args[0], head);
    if (!length || length->op != XR_XIR_ARRAY_LEN || length->type != XR_XIR_I64 || length->args[0] != vector ||
        !store || store->op != XR_XIR_LOCAL_NEW) return false;
    const XrXirInstruction *first = json_class_reader_value(body, store->args[0], (uint32_t)(store - body->instructions));
    JsonRecordArrayLoop loop;
    return first && first->op == XR_XIR_CONST_INT && first->type == XR_XIR_I64 && first->immediate == 0 &&
        json_array_reader_cell(types, body, store, first) &&
        json_array_reader_loop(body, row - 1, guard[0].args[0], guard[1].args[1], &loop) &&
        selected->args[1] == loop.index;
}

static bool json_rest_reader_field_ordinal(const XrXirTypes *types, const XrXirFunction *body,
    const XrXirInstruction *selected, const XrXirInstruction *scanner, unsigned key_argument) {
    uint32_t point = (uint32_t)(selected - body->instructions);
    const XrXirInstruction *ordinal = json_class_reader_value(body, selected->args[1], point);
    const XrXirInstruction *keys = json_class_reader_value(body, body->operands[scanner->args[0] + key_argument],
        (uint32_t)(scanner - body->instructions));
    return ordinal && ordinal->op == XR_XIR_CONST_INT && ordinal->type == XR_XIR_I64 && ordinal->immediate >= 0 &&
        keys && keys->op == XR_XIR_ARRAY_NEW && xir_json_array_element(types, keys->type) == XR_XIR_STRING &&
        (uint64_t)ordinal->immediate < keys->args[1];
}

/* An indexed Map row reads its token from the selected (key, offset) pair. */
static const XrXirInstruction *json_rest_reader_map_entry(const XrXirModule *module, const XrXirFunction *body,
    uint32_t owner, const XrXirInstruction *offset) {
    if (offset->op != XR_XIR_TUPLE_FIELD || offset->type != XR_XIR_I64 || offset->immediate != 1) return NULL;
    uint32_t point = (uint32_t)(offset - body->instructions);
    const XrXirInstruction *entry = json_class_reader_value(body, offset->args[0], point);
    if (!entry || entry->op != XR_XIR_ARRAY_GET) return NULL;
    const XrXirTypeNode *pair = xr_xir_tuple_signature(module->types, entry->type);
    if (!pair || pair->parameter_count != 2 || !pair->parameters || pair->parameters[0].type != XR_XIR_STRING ||
        pair->parameters[1].type != XR_XIR_I64 || pair->parameters[0].mode || pair->parameters[1].mode ||
        pair->parameters[0].escaping || pair->parameters[1].escaping) return NULL;
    const XrXirInstruction *entries = json_class_reader_value(body, entry->args[0], (uint32_t)(entry - body->instructions));
    return entries && xr_xir_array_element(module->types, entries->type) == entry->type &&
        json_rest_reader_call(module, body, entries, owner, "jsonParseRestRecordMapEntries", 3) &&
        json_rest_reader_array_cursor(module->types, body, entry, entry->args[0]) ? entries : NULL;
}

/* Trace selected tokens back to the original document and index. Array readers
 * may select child entries. Nested record selection retains its original policy. */
static XrXirStatus json_rest_reader_token(const XrXirModule *module, const XrXirFunction *body,
    const uint32_t *document, uint32_t owner, bool array, uint32_t token, uint32_t before, uint32_t *budget,
    XrCompileRequestControl *control) {
    uint32_t progress = 0;
    for (;;) {
        XrXirStatus status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) return status;
        if (!*budget) return XR_XIR_BUDGET;
        --*budget;
        const XrXirInstruction *selected = json_class_reader_value(body, token, before);
        if (!selected || selected->type != XR_XIR_I64) return XR_XIR_BAD_TYPE;
        if (array && selected->op == XR_XIR_TUPLE_FIELD) {
            const XrXirInstruction *map = json_rest_reader_map_entry(module, body, owner, selected);
            if (!map) return XR_XIR_BAD_TYPE;
            const uint32_t *arguments = body->operands + map->args[0];
            if (arguments[0] != document[0] || arguments[1] != document[1]) return XR_XIR_BAD_TYPE;
            token = arguments[2];
            before = (uint32_t)(map - body->instructions);
            continue;
        }
        if (selected->op != XR_XIR_ARRAY_GET) return XR_XIR_BAD_TYPE;
        uint32_t vector = selected->args[0];
        if (vector < document[2] || vector >= token) return XR_XIR_BAD_TYPE;
        const XrXirInstruction *nested = json_class_reader_value(body, vector, token - body->parameter_count);
        if (!nested || nested->type != body->instructions[1].type) return XR_XIR_BAD_TYPE;
        if (vector == document[2])
            return json_rest_reader_field_ordinal(module->types, body, selected, nested, 2) ? XR_XIR_OK : XR_XIR_BAD_TYPE;
        bool entries = array && json_rest_reader_call(module, body, nested, owner, "jsonParseRestArrayEntries", 3);
        if (entries) {
            if (!json_rest_reader_array_cursor(module->types, body, selected, vector)) return XR_XIR_BAD_TYPE;
        } else if (!json_rest_reader_call(module, body, nested, owner, "jsonParseRestNestedTokens", 6) ||
            !json_rest_reader_field_ordinal(module->types, body, selected, nested, 3)) return XR_XIR_BAD_TYPE;
        const uint32_t *arguments = body->operands + nested->args[0];
        if (arguments[0] != document[0] || arguments[1] != document[1] || (!entries && arguments[5] != 1))
            return XR_XIR_BAD_TYPE;
        token = arguments[2];
        before = vector - body->parameter_count;
    }
}

#include "xxir_json_rest_matrix_verify.inc.c"

static XrXirStatus json_rest_reader_return(const XrXirCompileContext *context, const XrXirProofContext *proof,
    const XrXirConstruction *construction, XrXirType schema, uint32_t result, uint32_t owner,
    XrCompileRequestControl *control) {
    const XrXirModule *module = proof->module;
    const XrXirFunction *body = &module->functions[proof->owner.declaration];
    const XrXirInstruction *output = &body->instructions[result];
    if (output->type != body->result || output->op != XR_XIR_STRUCT_NEW || !body->operands ||
        output->args[0] > body->operand_count || body->operand_count - output->args[0] < 2 || output->args[1] != 2)
        return XR_XIR_BAD_TYPE;
    uint32_t value_id = body->operands[output->args[0]], rest_id = body->operands[output->args[0] + 1];
    const XrXirInstruction *value = json_class_reader_value(body, value_id, result);
    const XrXirInstruction *rest = json_class_reader_value(body, rest_id, result);
    if (!value || !rest || value_id <= rest_id || value->type != schema ||
        !xr_xir_json_object_type(module->types, rest->type) ||
        !json_rest_reader_call(module, body, rest, owner, "jsonMaterializeRest", 4)) return XR_XIR_BAD_TYPE;
    const uint32_t *arguments = body->operands + rest->args[0];
    const XrXirInstruction *entries = json_class_reader_value(body, arguments[2], rest_id - body->parameter_count);
    if (arguments[0] != body->parameter_count || arguments[1] != body->parameter_count + 1 || !entries ||
        entries->type != body->instructions[1].type ||
        !json_rest_reader_call(module, body, entries, owner, "jsonParseWithRestTokens", 4) ||
        body->operands[entries->args[0]] != arguments[0] || body->operands[entries->args[0] + 1] != arguments[1])
        return XR_XIR_BAD_TYPE;

    XrXirStatus field_status = json_array_reader_fields(module, construction, body, entries, 2, schema, control);
    if (field_status != XR_XIR_OK) return field_status;
    const XrXirTypeNode *record = xr_xir_type_node(module->types, schema);
    const XrXirInstruction *count = json_class_reader_value(body, arguments[3], rest_id - body->parameter_count);
    if (!count || count->op != XR_XIR_CONST_INT || count->type != XR_XIR_I64 ||
        count->immediate != module->types->nominals->declarations[record->nominal.declaration].field_count)
        return XR_XIR_BAD_TYPE;

    bool derived = xr_xir_type_is_class(module->types, schema);
    uint32_t progress = 0, budget = context->limits.instructions;
    /* Indexed readers propagate panics out of the worker. No local unwind
     * may enter a checked preparation or publication branch. */
    for (uint32_t b = 0; b < body->block_count; ++b) {
        XrXirStatus status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) return status;
        if (body->blocks[b].unwind) return XR_XIR_BAD_TYPE;
    }
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        XrXirStatus status = xir_receive_step(control, &progress);
        if (status != XR_XIR_OK) return status;
        const XrXirInstruction *op = &body->instructions[i];
        if (json_class_reader_constructor(module, op) && (!derived || op != value)) return XR_XIR_BAD_TYPE;
        if (op->op != XR_XIR_CALL || op->immediate < 0 || (uint64_t)op->immediate >= module->function_count) continue;
        uint32_t helper = (uint32_t)op->immediate;
        XrXirType element = XR_XIR_UNIT;
        bool array = false;
        const char *reader = "jsonParseRestRecordMapEntries";
        static const struct { const char *name; XrXirType leaf; } array_readers[] = {
            {"jsonParseRestArrayEntries", XR_XIR_I64}, {"jsonParseRestIntArray", XR_XIR_I64},
            {"jsonParseRestStringArray", XR_XIR_STRING}, {"jsonParseRestBoolArray", XR_XIR_BOOL},
            {"jsonParseRestFloatArray", XR_XIR_F64},
        };
        for (size_t a = 0; a < sizeof(array_readers) / sizeof(*array_readers); ++a) {
            if (!json_codec_function(module, helper, owner, array_readers[a].name)) continue;
            array = true;
            reader = array_readers[a].name;
            element = array_readers[a].leaf;
            break;
        }
        bool nullable_leaf = false;
        if (!array) {
            static const XrXirType scalars[] = {XR_XIR_I64, XR_XIR_STRING, XR_XIR_BOOL, XR_XIR_F64};
            for (size_t t = 0; t < sizeof(scalars) / sizeof(*scalars); ++t) {
                const char *name = xir_json_rest_nullable_leaf_reader(scalars[t]);
                if (!json_codec_function(module, helper, owner, name)) continue;
                array = nullable_leaf = true;
                reader = name;
                element = scalars[t];
                break;
            }
        }
        if (!array) {
            if (json_codec_function(module, helper, owner, "jsonParseRestBoolMap")) {
                reader = "jsonParseRestBoolMap";
                element = XR_XIR_BOOL;
            } else if (json_codec_function(module, helper, owner, "jsonParseRestFloatMap")) {
                reader = "jsonParseRestFloatMap";
                element = XR_XIR_F64;
            } else if (!json_codec_function(module, helper, owner, reader)) continue;
        }
        bool exact = nullable_leaf ? xr_xir_nullable_element(module->types, op->type) == element :
            array ? xr_xir_array_element(module->types, op->type) == element :
            element == XR_XIR_UNIT || xr_xir_json_string_map_type(module->types, op->type, element);
        if (!exact || !json_rest_reader_call(module, body, op, owner, reader, 3)) return XR_XIR_BAD_TYPE;
        const uint32_t *input = body->operands + op->args[0];
        if (input[0] != arguments[0] || input[1] != arguments[1]) return XR_XIR_BAD_TYPE;
        status = json_rest_reader_token(module, body, arguments, owner, array, input[2], i, &budget, control);
        if (status != XR_XIR_OK) return status;
    }
    JsonRestMatrixProof output_proof = {.context=context,.module=module,.construction=construction,.body=body,.document=arguments,
        .owner=owner,.remaining=budget,.control=control};
    if (!derived) {
        XrXirStatus status = json_rest_matrix_fields(&output_proof, value, NULL, NULL, 128);
        xr_compile_resources_free(output_proof.uses);
        return status;
    }
    if (value->op != XR_XIR_CALL || !json_class_reader_constructor(module, value) || value_id + 1 != result + body->parameter_count)
        return XR_XIR_BAD_TYPE;
    const uint32_t fields = module->types->nominals->declarations[record->nominal.declaration].field_count;
    XrXirStatus status = XR_XIR_OK;
    uint32_t *parameters = fields ? xir_compile_calloc(context, fields, sizeof(*parameters), &status) : NULL;
    if (status == XR_XIR_OK)
        status = json_class_constructor_prove(context, proof, construction, schema, (uint32_t)value->immediate, parameters, control);
    if (status == XR_XIR_OK) status = json_rest_matrix_fields(&output_proof, value, NULL, parameters, 128);
    xr_compile_resources_free(output_proof.uses);
    xr_compile_resources_free(parameters);
    JsonClassReaderSchema exact = {.root=schema};
    return status == XR_XIR_OK ?
        xir_compile_json_constructor_schema(context, proof, schema, json_class_reader_schema, &exact, control) : status;
}

#include "xxir_json_reader_bodies.inc.c"

static XrXirStatus json_record_readers_verify(const XrXirCompileContext *context, const XrXirModule *module,
    const XrXirConstruction *construction, const XrXirJsonRecordReader *rows, uint32_t count, XrCompileRequestControl *control) {
    uint32_t progress = 0;
    const XrXirJsonCodecSite *site = xir_json_codec_site(construction);
    for (uint32_t r = 0; r < count; ++r) {
        const XrXirJsonRecordReader *row = &rows[r];
        if (row->module >= module->declarations->module_count || row->function >= module->function_count ||
            row->function == module->declarations->entry_function ||
            row->function == module->declarations->modules[row->module].initializer) return XR_XIR_BAD_STRUCTURE;
        const XrXirFunctionIdentity *identity = &module->declarations->functions[row->function];
        const XrXirFunction *body = &module->functions[row->function], *parser = &module->functions[site->caller];
        XrXirOp kind = xir_json_record_reader_kind(module, row);
        bool materialized = xr_xir_op_json_materialized_decode(kind);
        bool rest = kind == XR_XIR_JSON_PARSE_WITH_REST;
        bool nullable = kind == XR_XIR_OP_COUNT && xir_json_nullable_record_payload(module->types, body->result) == row->result;
        bool array = kind == XR_XIR_OP_COUNT && xir_json_lexical_record_array_element(module->types, body->result) == row->result;
        bool map = kind == XR_XIR_OP_COUNT && xir_json_record_map_element(module->types,
            xir_json_record_map_payload(module->types, body->result)) == row->result;
        XrXirType target = materialized ? xr_xir_nullable_element(module->types, body->result) : XR_XIR_UNIT;
        XrXirType materialized_map = xir_json_record_map_payload(module->types, target);
        bool map_result = materialized_map && xir_json_record_map_element(module->types, materialized_map) == row->result;
        if (identity->module != row->module || identity->exported || identity->nominal_owner ||
            identity->member_access || identity->native_callable || identity->capture_owner ||
            identity->capture_count || identity->method_kind || identity->test_role ||
            identity->promises || module->generics[row->function].parameter_count ||
            body->consume_parameter_count || body->escaping_parameter_count || body->parameter_count != 2 ||
            !body->parameters || body->parameters[1] != parser->parameters[1] ||
            !body->blocks || !body->block_count || !body->instructions || !body->instruction_count) return XR_XIR_BAD_TYPE;
        if (xir_json_codec_array_payload(module->types, row->result)) {
            XrXirStatus status;
            if (materialized) {
                if (body->error_type != XR_XIR_NEVER || !xir_json_scalar_array_decoder_owns_result(module, site, row))
                    return XR_XIR_BAD_TYPE;
                XrXirJsonDecodeProviders providers, *map_readers = NULL;
                XrXirType collection = xir_json_codec_array_payload(module->types, row->result);
                if (kind == XR_XIR_JSON_DECODE_VALUE && xir_json_scalar_map_array_element(module->types, collection)) {
                    status = xir_json_decode_exact_providers(module, construction, row->function, kind, &providers, control);
                    if (status != XR_XIR_OK) return status;
                    map_readers = &providers;
                }
                status = json_scalar_array_decode_verify(module->types, body, kind, row->result, map_readers, control);
            } else {
                if (kind != XR_XIR_OP_COUNT || body->parameters[0] != XR_XIR_STRING || body->error_type != parser->error_type ||
                    !xir_json_scalar_array_reader_owns_result(module, site, row)) return XR_XIR_BAD_TYPE;
                status = json_scalar_array_reader_verify(module, site, row->module, body, control);
            }
            if (status != XR_XIR_OK) return status;
            continue;
        }
        uint32_t rest_owner = UINT32_MAX;
        if (rest) {
            rest_owner = xir_json_rest_provider(module, row->function);
            if (rest_owner == UINT32_MAX || !xir_json_record_reader_owns_result(module, row) ||
                !json_rest_reader_scan(module, body, rest_owner)) return XR_XIR_BAD_TYPE;
        } else if (materialized) {
            if (kind == XR_XIR_JSON_DECODE_VALUE && xir_json_class_array_element(module->types, target) == row->result) {
                if (!xir_json_record_reader_owns_result(module, row) || body->error_type != XR_XIR_NEVER)
                    return XR_XIR_BAD_TYPE;
                XrXirProofContext proof = {module, {XR_XIR_CONTEXT_FUNCTION, row->function, 0}};
                XrXirStatus status = json_class_array_decode_verify(context, &proof, construction, body,
                    row->result, target, control);
                if (status != XR_XIR_OK) return status;
                continue;
            }
            if (!xr_xir_type_is_struct(module->types, row->result) ||
                !xir_json_record_reader_owns_result(module, row) || body->error_type != XR_XIR_NEVER ||
                (target != row->result && !map_result &&
                 xir_json_nullable_record_payload(module->types, target) != row->result)) return XR_XIR_BAD_TYPE;
        } else if (body->parameters[0] != XR_XIR_STRING || body->error_type != parser->error_type ||
            (nullable || array || map ? !xir_json_record_reader_owns_result(module, row) :
                body->result != row->result || !json_record_reader_scan(module, site, body, 0))) return XR_XIR_BAD_TYPE;
        XrXirProofContext proof = {module, {XR_XIR_CONTEXT_FUNCTION, row->function, 0}};
        if (array || map) {
            XrXirStatus status = json_record_collection_reader_verify(context, &proof, construction, site,
                body, row->result, map, control);
            if (status != XR_XIR_OK) return status;
        }
        bool derived = xr_xir_type_is_class(module->types, row->result);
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
            if (rest) {
                if (result + 1 != i) return XR_XIR_BAD_TYPE;
                status = json_rest_reader_return(context, &proof, construction, row->result, result, rest_owner, control);
                if (status != XR_XIR_OK) return status;
            } else if (materialized) {
                if (map_result) {
                    status = json_object_map_reader_return(module->types, body, result, target, materialized_map,
                        row->result, control);
                    if (status != XR_XIR_OK) return status;
                } else if (!json_object_reader_return(module->types, body, result, row->result)) return XR_XIR_BAD_TYPE;
            } else if (nullable) {
                if (result + 1 != i || !json_nullable_record_reader_return(module, site, body, result, row->result))
                    return XR_XIR_BAD_TYPE;
            } else if (array || map) {
                XrXirOp expected = map && xr_xir_nullable_element(module->types, body->result) ? XR_XIR_PHI : XR_XIR_PLACE_READ;
                if (result + 1 != i || value->op != expected || value->type != body->result) return XR_XIR_BAD_TYPE;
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

XR_FUNC XrXirStatus xir_json_record_readers_verify(const XrXirCompileContext *context, const XrXirModule *module,
    const XrXirConstruction *construction, XrCompileRequestControl *control) {
    uint32_t count;
    const XrXirJsonRecordReader *rows = xir_json_record_readers(construction, &count);
    if (!count) return XR_XIR_OK;
    if (!xir_json_codec_site(construction) || count > module->function_count) return XR_XIR_BAD_STRUCTURE;
    JsonReaderBodies view;
    XrXirStatus status = json_reader_bodies(context, module, rows, count, &view);
    if (status == XR_XIR_OK) status = json_record_readers_verify(context, &view.module, construction, rows, count, control);
    json_reader_bodies_free(&view);
    return status;
}
