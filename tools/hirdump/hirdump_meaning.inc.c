/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * hirdump_meaning.inc.c - Digests of functions that do not depend on numbering
 *
 * KEY CONCEPT:
 *   Checked code names types, functions, slots and literals by their place in
 *   the tables of one program. A change that adds a module or a type moves them
 *   all. Here every such number is replaced by what it stands for, so two
 *   functions have one digest when they do the same.
 */

typedef struct MeaningDump {
    const XrXirModule *module;
    uint64_t *types;      /* one digest for each constructed type, zero before the first question */
    uint32_t *first_slot; /* by module */
} MeaningDump;

XR_NO_SANITIZE_UNSIGNED
static uint64_t mix(uint64_t hash, const void *data, size_t length) {
    const uint8_t *bytes = data;
    for (size_t i = 0; i < length; ++i)
        hash = (hash ^ bytes[i]) * XR_FNV64_PRIME;
    return hash;
}

static uint64_t mix_number(uint64_t hash, uint64_t value) {
    return mix(hash, &value, sizeof(value));
}

static uint64_t mix_text(uint64_t hash, const char *bytes, uint32_t length) {
    return mix(mix_number(hash, length), bytes, length);
}

static uint64_t mix_module(const MeaningDump *d, uint64_t hash, uint32_t module) {
    const XrXirDeclarations *scope = d->module->declarations;
    return scope && module < scope->module_count ?
        mix_text(hash, scope->modules[module].name, scope->modules[module].name_length) : mix_number(hash, module);
}

static uint64_t mix_nominal(const MeaningDump *d, uint64_t hash, uint32_t declaration) {
    const XrXirNominalTable *table = d->module->types ? d->module->types->nominals : NULL;
    if (!table || declaration >= table->count)
        return mix_number(hash, declaration);
    XrXirLiteral module = table->declarations ? table->declarations[declaration].module :
        table->identities[declaration].module;
    XrXirLiteral name = table->declarations ? table->declarations[declaration].name : table->identities[declaration].name;
    return mix_text(mix_text(hash, module.bytes, module.length), name.bytes, name.length);
}

static uint64_t mix_type(MeaningDump *d, uint64_t hash, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(d->module->types, type);
    if (!node)
        return mix_number(hash, (uint64_t)type);
    uint64_t *known = &d->types[(uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE];
    if (!*known) {
        uint64_t own = mix_number(XR_FNV64_OFFSET_BASIS, node->kind);
        own = mix_number(mix_number(own, node->flags), node->parameter_count);
        own = mix_type(d, mix_type(d, own, node->element), node->result);
        for (uint32_t p = 0; p < xr_xir_type_parameter_slots(node); ++p) {
            own = mix_type(d, own, node->parameters[p].type);
            own = mix_number(mix_number(own, node->parameters[p].mode), node->parameters[p].escaping);
        }
        if (node->kind == XR_XIR_TYPE_NOMINAL)
            own = mix_nominal(d, own, node->nominal.declaration);
        for (uint32_t a = 0; a < node->nominal.argument_count; ++a)
            own = mix_type(d, own, node->nominal.arguments[a]);
        *known = own ? own : 1;
    }
    return mix_number(hash, *known);
}

/* Names that the compiler makes end in a place in some table. */
static uint32_t name_length(const XrXirFunction *function) {
    uint32_t length = 0;
    while (length < function->name_length && (function->name[0] != '$' || function->name[length] < '0' ||
            function->name[length] > '9'))
        ++length;
    return length;
}

static uint64_t mix_function(const MeaningDump *d, uint64_t hash, uint32_t function) {
    if (function >= d->module->function_count)
        return mix_number(hash, function);
    const XrXirFunction *body = &d->module->functions[function];
    const XrXirFunctionIdentity *identity = d->module->declarations && d->module->declarations->functions ?
        &d->module->declarations->functions[function] : NULL;
    if (identity) {
        hash = mix_number(mix_module(d, hash, identity->module), identity->method_kind);
        if (identity->nominal_owner)
            hash = mix_nominal(d, hash, identity->nominal_owner - 1);
    }
    return mix_text(hash, body->name, name_length(body));
}

static uint64_t mix_slot(const MeaningDump *d, uint64_t hash, uint32_t slot) {
    const XrXirDeclarations *scope = d->module->declarations;
    if (!scope || slot >= scope->slot_count)
        return mix_number(hash, slot);
    uint32_t module = scope->slots[slot].module;
    return mix_number(mix_module(d, hash, module), slot - d->first_slot[module]);
}

static uint64_t mix_literal(const MeaningDump *d, uint64_t hash, uint64_t literal) {
    const XrXirDeclarations *scope = d->module->declarations;
    return scope && literal < scope->literal_count ?
        mix_text(hash, scope->literals[literal].bytes, scope->literals[literal].length) : mix_number(hash, literal);
}

static uint64_t mix_instruction(MeaningDump *d, uint64_t hash, uint32_t function, const XrXirInstruction *op) {
    uint32_t args[2] = {op->args[0], op->args[1]}, targets[2] = {op->targets[0], op->targets[1]};
    bool numbered = true;
    hash = mix_type(d, mix_number(hash, op->op), op->type);
    switch (op->op) {
    case XR_XIR_CALL: case XR_XIR_INVOKE: case XR_XIR_GO: case XR_XIR_SCOPED_GO: case XR_XIR_GO_MAIN:
    case XR_XIR_SCOPED_GO_MAIN: case XR_XIR_GO_BACKGROUND: case XR_XIR_GO_MAIN_BACKGROUND: case XR_XIR_GO_PINNED:
    case XR_XIR_SCOPED_GO_PINNED: case XR_XIR_GO_PINNED_BACKGROUND: case XR_XIR_FUNCTION_REF:
    case XR_XIR_CLASS_METHOD_REF: case XR_XIR_GENERATOR_NEW:
        hash = mix_function(d, hash, (uint32_t)op->immediate);
        numbered = false;
        break;
    case XR_XIR_CALL_DEFAULT:
        hash = mix_function(d, hash, targets[0]);
        targets[0] = 0;
        break;
    case XR_XIR_INVOKE_DEFAULT:
        hash = mix_function(d, hash, args[0]);
        args[0] = 0;
        break;
    case XR_XIR_CALL_REQUIREMENT: case XR_XIR_INVOKE_REQUIREMENT: {
        const XrXirInterfaceTable *table = d->module->types ? d->module->types->interfaces : NULL;
        const uint32_t owner = xr_xir_required_interface(op);
        if (table && owner < table->count) {
            const XrXirInterfaceDeclaration *interface = &table->declarations[owner];
            hash = mix_text(mix_text(hash, interface->module.bytes, interface->module.length), interface->name.bytes,
                interface->name.length);
            hash = mix_number(hash, xr_xir_required_member(op));
            numbered = false;
        }
        break;
    }
    case XR_XIR_SLOT_PLACE:
        hash = mix_slot(d, hash, (uint32_t)op->immediate);
        numbered = false;
        break;
    case XR_XIR_CONST_STRING:
        hash = mix_literal(d, hash, (uint64_t)op->immediate);
        numbered = false;
        break;
    case XR_XIR_ERROR_IS:
        hash = mix_type(d, hash, (XrXirType)op->immediate);
        numbered = false;
        break;
    case XR_XIR_MAP_LITERAL: numbered = false; break; /* names the places of its items */
    default: break;
    }
    for (uint32_t i = 0; i < 2; ++i)
        hash = mix_number(mix_number(hash, args[i]), targets[i]);
    if (numbered)
        hash = mix_number(hash, (uint64_t)op->immediate);
    const XrXirGeneric *generic = d->module->generics ? &d->module->generics[function] : NULL;
    for (uint32_t a = 0; generic && a < op->type_arguments[1]; ++a)
        hash = mix_type(d, hash, generic->arguments[op->type_arguments[0] + a]);
    return hash;
}

static uint64_t function_meaning(MeaningDump *d, uint32_t index) {
    const XrXirFunction *f = &d->module->functions[index];
    uint64_t hash = mix_function(d, XR_FNV64_OFFSET_BASIS, index);
    if (d->module->declarations && d->module->declarations->functions)
        hash = mix_number(hash, d->module->declarations->functions[index].promises);
    for (uint32_t p = 0; p < f->parameter_count; ++p)
        hash = mix_type(d, hash, f->parameters[p]);
    hash = mix_type(d, mix_type(d, hash, f->result), f->error_type);
    for (uint32_t p = 0; p < f->consume_parameter_count; ++p)
        hash = mix_number(hash, f->consume_parameters[p]);
    for (uint32_t p = 0; p < f->escaping_parameter_count; ++p)
        hash = mix_number(hash, f->escaping_parameters[p] + UINT64_C(0x100000000));
    for (uint32_t b = 0; b < f->block_count; ++b)
        hash = mix_number(mix_number(mix_number(hash, f->blocks[b].first), f->blocks[b].count), f->blocks[b].unwind);
    for (uint32_t i = 0; i < f->instruction_count; ++i)
        hash = mix_instruction(d, hash, index, &f->instructions[i]);
    for (uint32_t i = 0; i < f->operand_count; ++i)
        hash = mix_number(hash, f->operands[i]);
    return hash;
}

static void meaning_free(MeaningDump *d) {
    xr_compile_resources_free(d->types);
    xr_compile_resources_free(d->first_slot);
}

static XrXirStatus meaning_new(const XrXirArtifact *checked, MeaningDump *d) {
    XrXirStatus status = XR_XIR_OK;
    const XrXirDeclarations *scope = checked->module.declarations;
    *d = (MeaningDump){.module = &checked->module};
    if (checked->module.types && checked->module.types->count)
        d->types = xir_compile_calloc(&checked->context, checked->module.types->count, sizeof(*d->types), &status);
    if (scope && scope->module_count)
        d->first_slot = xir_compile_calloc(&checked->context, scope->module_count, sizeof(*d->first_slot), &status);
    for (uint32_t s = status == XR_XIR_OK && scope ? scope->slot_count : 0; s--;)
        d->first_slot[scope->slots[s].module] = s;
    return status;
}
