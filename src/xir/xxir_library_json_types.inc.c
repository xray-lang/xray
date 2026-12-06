/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XXIR_LIBRARY_JSON_TYPES_INC
#define XXIR_LIBRARY_JSON_TYPES_INC
#include "xxir_library_prelude.inc.c"
static bool library_json_with_rest(const XrXirTypes *types, const XrXirNominalDeclaration *record) {
    if (record->kind != XR_XIR_NOMINAL_STRUCT || record->exported != 1 || record->flags || record->parent ||
        record->parameter_count != 1 || !record->constraints || record->constraints[0].markers ||
        record->constraints[0].interface_count || record->variant_count || record->native.native_id ||
        record->field_count != 2 || !record->fields)
        return false;
    const XrXirNominalField *value = &record->fields[0], *rest = &record->fields[1];
    const XrXirTypeNode *map = xr_xir_type_node(types, rest->type);
    bool value_name = false, rest_name = false;
    return value->type == (XrXirType)XR_XIR_TYPE_PARAMETER_BASE && value->flags == XR_XIR_FIELD_MUTABLE &&
        rest->flags == XR_XIR_FIELD_MUTABLE && map && map->kind == XR_XIR_TYPE_MAP &&
        map->element == XR_XIR_STRING && map->result == XR_XIR_JSON_VALUE &&
        library_prelude_literal(value->name, "value", &value_name) == XR_XIR_OK && value_name &&
        library_prelude_literal(rest->name, "rest", &rest_name) == XR_XIR_OK && rest_name;
}

/* A checked namespace may already belong to a library or a prior REPL input.
 * Admit the governed declarations with their empty initializer. */
static XrXirStatus library_json_types_validate(const XrXirModule *owned, uint32_t index,
    XrCompileRequestControl *control) {
    const XrXirDeclarations *d = owned->declarations;
    if (!d || index >= d->module_count) return XR_XIR_BAD_STRUCTURE;
    const XrXirSourceModule *owner = &d->modules[index];
    bool canonical = false;
    XrXirStatus status = library_prelude_literal((XrXirLiteral){owner->name, owner->name_length},
        xir_json_types_canonical, &canonical);
    if (status != XR_XIR_OK || !canonical) return status;
    if (owner->lexical_scope || owner->storage != XR_XIR_MODULE_FRESH_STORAGE ||
        owner->dependency_count || owner->initializer >= owned->function_count ||
        !owned->types || !owned->types->nominals) return XR_XIR_BAD_STRUCTURE;
    uint32_t rows = 0;
    const XrXirFunction *init = &owned->functions[owner->initializer];
    /* Source module initializers use the general Error signature. The checked body is one Unit return. */
    if (init->parameter_count || init->result != XR_XIR_UNIT || init->error_type != XR_XIR_ERROR || init->block_count != 1 ||
        init->instruction_count != 1 || init->operand_count || init->blocks[0].first || init->blocks[0].count != 1 ||
        init->instructions[0].op != XR_XIR_RETURN || init->instructions[0].type != XR_XIR_UNIT)
        goto invalid;
    const XrXirNominalTable *table = owned->types->nominals;
    enum { enum_count = sizeof(xir_json_enums) / sizeof(*xir_json_enums) };
    uint32_t declarations[enum_count];
    uint32_t with_rest = UINT32_MAX;
    for (size_t e = 0; e < enum_count; ++e) declarations[e] = UINT32_MAX;
    for (uint32_t i = 0; i < table->count; ++i) {
        status = xir_receive_step(control, &rows);
        if (status != XR_XIR_OK) return status;
        const XrXirNominalDeclaration *record = &table->declarations[i];
        bool local = false, named = false;
        if (library_prelude_literal(record->module, xir_json_types_canonical, &local) != XR_XIR_OK)
            goto invalid;
        if (!local) continue;
        if (library_prelude_literal(record->name, "WithRest", &named) != XR_XIR_OK) goto invalid;
        if (named) {
            if (with_rest != UINT32_MAX || !library_json_with_rest(owned->types, record)) goto invalid;
            with_rest = i;
            continue;
        }
        size_t e = 0;
        for (; e < enum_count; ++e) {
            if (library_prelude_literal(record->name, xir_json_enums[e].name, &named) != XR_XIR_OK) goto invalid;
            if (named) break;
        }
        if (e == enum_count || declarations[e] != UINT32_MAX || record->kind != XR_XIR_NOMINAL_ENUM ||
            record->exported != 1 || record->flags || record->parent || record->parameter_count ||
            record->field_count || record->native.native_id ||
            record->variant_count != xir_json_enums[e].variant_count)
            goto invalid;
        for (uint32_t v = 0; v < record->variant_count; ++v) {
            const XrXirNominalVariant *variant = &record->variants[v];
            if (variant->field_count ||
                library_prelude_literal(variant->name, xir_json_enums[e].variants[v], &named) != XR_XIR_OK ||
                !named) goto invalid;
        }
        declarations[e] = i;
    }
    for (size_t e = 0; e < enum_count; ++e) {
        /* Earlier Checked providers carry the three original enums. */
        if (declarations[e] == UINT32_MAX && strcmp(xir_json_enums[e].name, "PathError")) goto invalid;
    }
    if (with_rest == UINT32_MAX) goto invalid;
    const XrXirInterfaceTable *interfaces = owned->types->interfaces;
    for (uint32_t i = 0; interfaces && i < interfaces->count; ++i) {
        status = xir_receive_step(control, &rows);
        if (status != XR_XIR_OK) return status;
        bool local = false;
        if (library_prelude_literal(interfaces->declarations[i].module,
                xir_json_types_canonical, &local) != XR_XIR_OK || local) goto invalid;
    }
    for (uint32_t i = 0; i < owned->function_count; ++i) {
        status = xir_receive_step(control, &rows);
        if (status != XR_XIR_OK) return status;
        if (d->functions[i].module == index && i != owner->initializer) goto invalid;
    }
    for (uint32_t i = 0; i < d->slot_count; ++i) {
        status = xir_receive_step(control, &rows);
        if (status != XR_XIR_OK) return status;
        if (d->slots[i].module == index) goto invalid;
    }
    if (d->implementations) {
        for (uint32_t i = 0; i < d->implementations->count; ++i) {
            status = xir_receive_step(control, &rows);
            if (status != XR_XIR_OK) return status;
            uint32_t nominal = d->implementations->records[i].nominal_declaration;
            if (nominal == with_rest) goto invalid;
            for (size_t e = 0; e < enum_count; ++e) {
                if (nominal == declarations[e]) goto invalid;
            }
        }
    }
    return XR_XIR_OK;
invalid:
    return XR_XIR_BAD_STRUCTURE;
}
#endif
