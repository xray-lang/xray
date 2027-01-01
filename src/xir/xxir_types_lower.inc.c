/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_types_lower.inc.c - Remove template expressions from owned Lowered types
 *
 * KEY CONCEPT:
 *   Compaction remaps all consumers before the artifact is published.
 */
/* Every row that holds a type is renumbered here, and a type that is left out
 * names another one afterwards. A new field stops the build at this place: add
 * the field to the function named here when it holds a type, then the size. */
#if UINTPTR_MAX == UINT64_MAX
#define LOWERED_TYPES_OF(row, bytes, place) _Static_assert(sizeof(row) == (bytes), "renumber the types of a new field in " place)
LOWERED_TYPES_OF(XrXirTypeNode, 72, "lower_type_node");
LOWERED_TYPES_OF(XrXirFunction, 112, "lower_type_uses");
LOWERED_TYPES_OF(XrXirInstruction, 40, "lower_type_uses");
LOWERED_TYPES_OF(XrXirDeclarations, 168, "lower_type_uses");
LOWERED_TYPES_OF(XrXirFunctionIdentity, 48, "lower_type_uses");
LOWERED_TYPES_OF(XrXirSlot, 16, "lower_type_uses");
LOWERED_TYPES_OF(XrXirHashableWitness, 12, "lower_type_uses");
LOWERED_TYPES_OF(XrXirOrigin, 40, "lower_provenance");
LOWERED_TYPES_OF(XrXirEffectArgument, 8, "lower_provenance");
#undef LOWERED_TYPES_OF
#endif
static bool lower_type_id(XrXirType *type, const uint32_t *map, uint32_t count) {
    uint32_t id = (uint32_t) *type;
    if (id >= XR_XIR_TYPE_PARAMETER_BASE && id < XR_XIR_TYPE_PARAMETER_LIMIT) return false;
    if (id < XR_XIR_CONSTRUCTED_TYPE_BASE || id >= XR_XIR_CONSTRUCTED_TYPE_LIMIT) return true;
    uint32_t index = id - XR_XIR_CONSTRUCTED_TYPE_BASE;
    if (index >= count || map[index] == UINT32_MAX) return false;
    *type = (XrXirType) map[index]; return true;
}
static bool lower_type_node(XrXirTypeNode *node, const uint32_t *map, uint32_t count) {
    if (!lower_type_id(&node->element, map, count) || !lower_type_id(&node->result, map, count)) return false;
    XrXirCallableParameter *parameters = (XrXirCallableParameter *) node->parameters;
    for (uint32_t p = 0; p < xr_xir_type_parameter_slots(node); ++p)
        if (!lower_type_id(&parameters[p].type, map, count)) return false;
    XrXirType *arguments = (XrXirType *) node->nominal.arguments, *fields = (XrXirType *) node->nominal.fields;
    for (uint32_t p = 0; p < node->nominal.argument_count; ++p)
        if (!lower_type_id(&arguments[p], map, count)) return false;
    for (uint32_t f = 0; f < node->nominal.field_count; ++f)
        if (!lower_type_id(&fields[f], map, count)) return false;
    return true;
}
static XrXirStatus lower_provenance(XrXirModule *module, const uint32_t *map,
    uint32_t count, XrXirCompileContext *budget, XrCompileRequestControl *control) {
    XrXirStatus allocation_status = XR_XIR_OK;
    XrXirProvenance *proof = (XrXirProvenance *)module->provenance;
    if (!proof) return XR_XIR_OK;
    if (!xir_effect_kind_is_closed(proof->kind)) return XR_XIR_BAD_STAGE;
    for (uint32_t f = 0; f < proof->count; ++f) {
        if (control) { XrXirStatus status=lower_control_poll(control);if (status!=XR_XIR_OK) return status; }
        XrXirOrigin *origin = &proof->origins[f];

        XrXirType *arguments = (XrXirType *)origin->arguments;
        for (uint32_t a = 0; a < origin->argument_count; ++a)
            if (!lower_type_id(&arguments[a], map, count)) return XR_XIR_BAD_TYPE;

        XrXirEffectArgument *effects = (XrXirEffectArgument *)origin->effect_arguments;
        for (uint32_t a = 0; a < origin->effect_argument_count; ++a)
            if (!lower_type_id(&effects[a].type, map, count)) return XR_XIR_BAD_TYPE;
        const XrXirFunction *source = &proof->source->module.functions[origin->function];
        XrXirFunction *function = (XrXirFunction *)&module->functions[f];
        /* Complete checking proved the default advertisement before remapping.
         * Its spelling stays unchanged; variant suffixes use the new type IDs.
         * The final provenance checker independently rebuilds both identities. */

        if (!origin->argument_count && function->name_length == source->name_length) continue;
        uint64_t capacity = (uint64_t)source->name_length + 32 +
            (uint64_t)origin->argument_count * 12 + (uint64_t)origin->effect_argument_count * 26;
        if ((capacity > UINT32_MAX) || (capacity > SIZE_MAX)) return XR_XIR_BUDGET;

        char *name = xir_compile_alloc(budget, (size_t)capacity, &allocation_status);
        if (!name) return allocation_status;
        memcpy(name, source->name, source->name_length);
        size_t at = source->name_length;
        for (uint32_t a = 0; a <= origin->argument_count; ++a) {
            int n = snprintf(name + at, (size_t)capacity - at, a ? ":%u" : "$%u",
                (unsigned)(a ? arguments[a - 1] : origin->function));
            if (n < 0 || (size_t)n >= capacity - at) { xr_compile_resources_free(name); return XR_XIR_BAD_STRUCTURE; }
            at += (size_t)n;
        }
        for (uint32_t a = 0; a < origin->effect_argument_count; ++a) {
            int n = snprintf(name + at, (size_t)capacity - at, "@%u:%u",
                effects[a].parameter, (unsigned)effects[a].type);
            if (n < 0 || (size_t)n >= capacity - at) { xr_compile_resources_free(name); return XR_XIR_BAD_STRUCTURE; }
            at += (size_t)n;
        }
        xr_compile_resources_free((void *)function->name); function->name = name; function->name_length = (uint32_t)at;
    }
    return XR_XIR_OK;
}

static XrXirStatus lower_type_uses(XrXirModule *module, const uint32_t *map, uint32_t count, XrXirCompileContext *budget, XrCompileRequestControl *control) {
    XrXirFunction *functions = (XrXirFunction *) module->functions;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        if (control) { XrXirStatus status=lower_control_poll(control);if (status!=XR_XIR_OK) return status; }
        XrXirFunction *function = &functions[f];

        if (!lower_type_id(&function->result, map, count)) return XR_XIR_BAD_TYPE;
        if (!lower_type_id(&function->error_type, map, count)) return XR_XIR_BAD_TYPE;
        XrXirType *parameters = (XrXirType *) function->parameters;
        for (uint32_t p = 0; p < function->parameter_count; ++p)
            if (!lower_type_id(&parameters[p], map, count)) return XR_XIR_BAD_TYPE;
        XrXirInstruction *ops = (XrXirInstruction *) function->instructions;
        for (uint32_t i = 0; i < function->instruction_count; ++i) {
            if (control && !(i&255u)) { XrXirStatus status=lower_control_poll(control);if (status!=XR_XIR_OK) return status; }
            if (!lower_type_id(&ops[i].type, map, count)) return XR_XIR_BAD_TYPE;
            if (ops[i].op == XR_XIR_ERROR_IS) {
                XrXirType target = (XrXirType) ops[i].immediate;

                if (!lower_type_id(&target, map, count)) return XR_XIR_BAD_TYPE;
                ops[i].immediate = target;
            }
        }
    }
    if (module->declarations) {

        XrXirSlot *slots = (XrXirSlot *) module->declarations->slots;
        for (uint32_t s = 0; s < module->declarations->slot_count; ++s)
            if (!lower_type_id(&slots[s].type, map, count)) return XR_XIR_BAD_TYPE;
        /* The map keeps the order of the types, so the rows stay sorted. */
        XrXirHashableWitness *witnesses = (XrXirHashableWitness *) module->declarations->hashable_witnesses;
        for (uint32_t w = 0; w < module->declarations->hashable_witness_count; ++w)
            if (!lower_type_id(&witnesses[w].nominal_type, map, count)) return XR_XIR_BAD_TYPE;
    }
    return lower_provenance(module, map, count, budget, control);
}
static XrXirStatus lower_place_loans(XrXirModule *module, XrCompileRequestControl *control) {
    for (uint32_t f = 0; f < module->function_count; ++f) {
        XrXirStatus status = lower_control_poll(control);
        if (status != XR_XIR_OK) return status;
        XrXirFunction *function = (XrXirFunction *) &module->functions[f];
        if (!xir_function_lends_places(function)) continue;
        xir_function_settle_loans(function);
        if (function->operand_count) continue;
        xr_compile_resources_free((void *) function->operands);
        function->operands = NULL;
    }
    return XR_XIR_OK;
}
/* Compile-time evaluation keeps each binding in a Cell, so the pool gets the
 * Cell of every type that a binding has. Existing type ids do not change. */
static XrXirStatus lower_binding_cells(XrXirModule *module, XrXirCompileContext *budget, XrCompileRequestControl *control) {
    XrXirStatus status = XR_XIR_OK;
    XrXirTypes *types = (XrXirTypes *) module->types;
    uint32_t count = types ? types->count : 0, missing = 0;
    uint8_t *known = xir_compile_calloc(budget, (size_t) XR_XIR_CONSTRUCTED_TYPE_BASE + count, 1, &status);
    if (!known) return status;
    for (uint32_t t = 0; t < count; ++t)
        if (types->nodes[t].kind == XR_XIR_TYPE_CELL) known[(uint32_t) types->nodes[t].element] = 1;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        if (control && (status = lower_control_poll(control)) != XR_XIR_OK) goto done;
        const XrXirFunction *function = &module->functions[f];
        for (uint32_t i = 0; i < function->instruction_count; ++i) {
            const XrXirInstruction *op = &function->instructions[i];
            if (xr_xir_place_op_kind(op->op) != XR_XIR_PLACE_LOCAL || xr_xir_type_is_cell(types, op->type) ||
                known[(uint32_t) op->type]) continue;
            known[(uint32_t) op->type] = 2;
            ++missing;
        }
    }
    if (!missing) goto done;
    if (missing > XR_XIR_CONSTRUCTED_TYPE_LIMIT - XR_XIR_CONSTRUCTED_TYPE_BASE - count) { status = XR_XIR_BUDGET; goto done; }
    XrXirTypes *created = types ? NULL : xir_compile_calloc(budget, 1, sizeof(*created), &status);
    if (!types && !created) goto done;
    XrXirTypeNode *nodes = xir_compile_calloc(budget, (size_t) count + missing, sizeof(*nodes), &status);
    if (!nodes) { xr_compile_resources_free(created); goto done; }
    if (created) module->types = types = created;
    if (count) memcpy(nodes, types->nodes, (size_t) count * sizeof(*nodes));
    for (uint32_t t = 0, at = count; at < count + missing; ++t)
        if (known[t] == 2) nodes[at++] = (XrXirTypeNode) {.kind = XR_XIR_TYPE_CELL, .element = (XrXirType) t};
    xr_compile_resources_free((void *) types->nodes);
    types->nodes = nodes; types->count = count + missing;
done:
    xr_compile_resources_free(known);
    return status;
}
static XrXirStatus lower_nominal_types(XrXirModule *module, XrXirCompileContext *budget, XrCompileRequestControl *control) {
    XrXirStatus allocation_status = XR_XIR_OK;
    XrXirTypes *types = (XrXirTypes *) module->types;
    if (!types || !types->nominals) return XR_XIR_OK;
    const XrXirNominalTable *table = types->nominals;
    if (!table->declarations || table->identities) return XR_XIR_BAD_STAGE;
    uint32_t count = types->count;
    XrXirStatus status=XR_XIR_OK;

    for (uint32_t i = 0; i < count; ++i) {
        if (control && !(i&255u) && (status=lower_control_poll(control))!=XR_XIR_OK) return status;
        const XrXirTypeNode *node = &types->nodes[i];
        if (node->kind == XR_XIR_TYPE_NOMINAL && !node->parameter_span &&
            node->nominal.field_count != table->declarations[node->nominal.declaration].field_count) return XR_XIR_BAD_STAGE;
    }
    uint64_t bytes = (uint64_t) count * sizeof(uint32_t);
    if (bytes > SIZE_MAX) return XR_XIR_BUDGET;

    uint32_t *map = count ? xir_compile_alloc(budget, (size_t) bytes, &allocation_status) : NULL;
    if (count && !map) return allocation_status;
    uint32_t closed = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (control && !(i&255u) && (status=lower_control_poll(control))!=XR_XIR_OK) { xr_compile_resources_free(map);return status; }
        map[i] = types->nodes[i].parameter_span ? UINT32_MAX : XR_XIR_CONSTRUCTED_TYPE_BASE + closed++;
    }
    XrXirNominalTable *identities = NULL;
    status = xr_xir_compile_nominal_project(budget, table, control, &identities);
    if (status != XR_XIR_OK) { xr_compile_resources_free(map); return status; }
    xr_xir_compile_nominal_free((XrXirNominalTable *) table); types->nominals = identities;
    XrXirTypeNode *nodes = (XrXirTypeNode *) types->nodes;
    for (uint32_t i = 0; i < count; ++i) {
        if (control && !(i&255u) && (status=lower_control_poll(control))!=XR_XIR_OK) break;
        XrXirTypeNode *node = &nodes[i];
        if (map[i] == UINT32_MAX) {

            xr_compile_resources_free((void *) node->parameters); xr_compile_resources_free((void *) node->nominal.arguments); xr_compile_resources_free((void *) node->nominal.fields);
            memset(node, 0, sizeof(*node)); continue;
        }

        if (!lower_type_node(node, map, count)) { status = XR_XIR_BAD_TYPE; break; }
        uint32_t target = map[i] - XR_XIR_CONSTRUCTED_TYPE_BASE;
        if (target != i) {

            nodes[target] = *node; memset(node, 0, sizeof(*node));
        }
    }
    if (status == XR_XIR_OK) {
        types->count = closed;
        if (!closed) { xr_compile_resources_free(nodes); types->nodes = NULL; }
        status = lower_type_uses(module, map, count, budget, control);
    }
    xr_compile_resources_free(map); return status;
}
