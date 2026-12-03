/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XXIR_LIBRARY_JSON_TYPES_INC
#define XXIR_LIBRARY_JSON_TYPES_INC
#include "xxir_library_prelude.inc.c"
/* A checked namespace may already belong to a library or a prior REPL input.
 * Only the ordinary enum inventory and its empty initializer are admitted. */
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
    for (size_t e = 0; e < enum_count; ++e) declarations[e] = UINT32_MAX;
    for (uint32_t i = 0; i < table->count; ++i) {
        status = xir_receive_step(control, &rows);
        if (status != XR_XIR_OK) return status;
        const XrXirNominalDeclaration *record = &table->declarations[i];
        bool local = false, named = false;
        if (library_prelude_literal(record->module, xir_json_types_canonical, &local) != XR_XIR_OK)
            goto invalid;
        if (!local) continue;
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
        if (declarations[e] == UINT32_MAX) goto invalid;
    }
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
            for (size_t e = 0; e < enum_count; ++e) {
                if (d->implementations->records[i].nominal_declaration == declarations[e]) goto invalid;
            }
        }
    }
    return XR_XIR_OK;
invalid:
    return XR_XIR_BAD_STRUCTURE;
}
#endif
