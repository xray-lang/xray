/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_outline.inc.c - What the program tree is told of a checked module
 *
 * KEY CONCEPT:
 *   A module that came in checked has declarations and no source. The tree
 *   borrows its types, so the artifact outlives the tree.
 */
typedef struct SourceOutline {
    const XrXirModule *library;
    uint32_t module;
    XrHirOutline view;
    XrHirOutlineFunction *functions;
} SourceOutline;

static uint32_t source_outline_promises(uint32_t promises) {
    return (promises & XR_XIR_FUNCTION_NO_SUSPEND ? XR_HIR_DEF_NO_SUSPEND : 0u) |
        (promises & XR_XIR_FUNCTION_NO_ALLOC ? XR_HIR_DEF_NO_ALLOC : 0u) |
        (promises & XR_XIR_FUNCTION_SUSPENDS ? XR_HIR_DEF_SUSPENDS : 0u) |
        (promises & XR_XIR_FUNCTION_GENERATOR ? XR_HIR_DEF_GENERATOR : 0u) |
        (promises & XR_XIR_FUNCTION_OVERRIDE ? XR_HIR_DEF_OVERRIDE : 0u) |
        (promises & XR_XIR_FUNCTION_UNSAFE ? XR_HIR_DEF_UNSAFE : 0u) |
        (promises & XR_XIR_FUNCTION_MAIN ? XR_HIR_DEF_MAIN : 0u) |
        (promises & XR_XIR_FUNCTION_PINNED ? XR_HIR_DEF_PINNED : 0u);
}
/* A place parameter holds a cell, and its declaration names what is inside. */
static XrXirType source_outline_declared(const XrXirTypes *types, XrXirType type) {
    return xr_xir_type_is_cell(types, type) ? xr_xir_cell_element(types, type) : type;
}
static XrXirLiteral source_outline_name(const XrXirParameterNames *names, uint32_t parameter) {
    return names && parameter < names->count ? names->names[parameter] : (XrXirLiteral){NULL, 0};
}
static bool source_outline_optional(const XrXirModule *library, uint32_t function, uint32_t parameter) {
    for (uint32_t d = 0; library->defaults && d < library->defaults->count; ++d) {
        const XrXirDefaultBinding *row = &library->defaults->records[d];
        if (row->owner_kind == XR_XIR_DEFAULT_PARAMETER && row->owner == function && row->ordinal == parameter)
            return true;
    }
    return false;
}
/* A function that the source of the module declared under this name. */
static bool source_outline_visible(SourceContext *ctx, const SourceOutline *outline, uint32_t index, bool *visible) {
    const XrXirModule *library = outline->library;
    const XrXirFunctionIdentity *identity = &library->declarations->functions[index];
    const XrXirFunction *function = &library->functions[index];
    bool helper = false;
    *visible = false;
    if (identity->module != outline->module || identity->capture_owner ||
        index == library->declarations->modules[outline->module].initializer ||
        identity->method_kind == XR_XIR_MEMBER_HELPER || identity->method_kind == XR_XIR_MATERIALIZER ||
        identity->method_kind == XR_XIR_CONSTRUCTOR_FIELDS) return true;
    if (!source_library_bound_helper(ctx, library, index, &helper)) return false;
    if (helper) return true;
    /* The checker gives a type that writes no constructor one of its own. */
    if (identity->nominal_owner && identity->method_kind != XR_XIR_CONSTRUCTOR) {
        *visible = true;
        return true;
    }
    const char *name = source_library_owned_name(ctx, function->name, function->name_length);
    return name && source_library_source_name(ctx, name, function->name_length, visible);
}
static bool source_outline_function(SourceContext *ctx, SourceOutline *outline, uint32_t index) {
    const XrXirModule *library = outline->library;
    const XrXirTypes *types = library->types;
    const XrXirFunctionIdentity *identity = &library->declarations->functions[index];
    const XrXirFunction *function = &library->functions[index];
    const XrXirParameterNames *names =
        xr_xir_parameter_names_find(library->declarations, XR_XIR_PARAMETER_FUNCTION, index, 0);
    const uint32_t offset = identity->method_kind == XR_XIR_READ_METHOD ? 1 : 0;
    if (offset > function->parameter_count)
        return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "library method has no receiver");
    const uint32_t count = function->parameter_count - offset;
    XrHirOutlineParameter *parameters = source_alloc(ctx, count ? count : 1, sizeof(*parameters));
    if (!parameters) return false;
    for (uint32_t p = 0; p < count; ++p)
        parameters[p] = (XrHirOutlineParameter){
            .name = source_outline_name(names, p),
            .type = source_outline_declared(types, function->parameters[p + offset]),
            .mode = (uint8_t)xr_xir_declared_parameter_mode(types, function->parameters[p + offset],
                function->consume_parameters, function->consume_parameter_count, p + offset),
            .optional = source_outline_optional(library, index, p + offset),
            .escaping = xr_xir_function_parameter_escaping(function, p + offset)};
    const uint32_t generic = library->generics ? library->generics[index].parameter_count : 0;
    const uint32_t outer = identity->nominal_owner ?
        types->nominals->declarations[identity->nominal_owner - 1].parameter_count : 0;
    const uint8_t code = source_library_operator(identity, function);
    if (code) {
        /* A static method has no receiver. Check the operand which owns
         * the operator before making this declaration available by type. */
        const bool comparison = code == XR_HIR_EQUAL + 1 || code == XR_HIR_LESS + 1;
        const uint32_t arity = code == XR_HIR_NEGATE + 1 ? 1 : 2;
        const XrXirNominalDeclaration *owner = &types->nominals->declarations[identity->nominal_owner - 1];
        if (count != arity || function->result == XR_XIR_UNIT || function->error_type != XR_XIR_NEVER ||
            generic != outer || identity->member_access != XR_XIR_MEMBER_PUBLIC ||
            (identity->promises & ~XR_XIR_FUNCTION_NO_ALLOC) != XR_XIR_FUNCTION_NO_SUSPEND ||
            identity->native_callable || function->consume_parameter_count || function->escaping_parameter_count ||
            (owner->kind == XR_XIR_NOMINAL_CLASS && (owner->flags & XR_XIR_NOMINAL_OPEN)))
            return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "invalid operator in library");
        for (uint32_t p = 0; p < count; ++p)
            if (parameters[p].optional || parameters[p].mode != XR_PARAM_READ)
                return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "invalid operator parameter in library");
        if (comparison) {
            const uint32_t derived = code == XR_HIR_EQUAL + 1 ? XR_XIR_NOMINAL_DERIVE_EQUAL : XR_XIR_NOMINAL_DERIVE_LESS;
            if ((owner->flags & derived) || function->parameters[1] != function->parameters[0] || function->result != XR_XIR_BOOL)
                return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "invalid comparison in library");
        }
        const bool reversed = count == 2 && xr_xir_type_is_number(function->parameters[0]);
        const XrXirTypeNode *operand = xr_xir_type_node(types, function->parameters[reversed ? 1 : 0]);
        if (!operand || operand->kind != XR_XIR_TYPE_NOMINAL ||
            operand->nominal.declaration + 1 != identity->nominal_owner || operand->nominal.argument_count != outer)
            return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "invalid operator owner in library");
        for (uint32_t i = 0; i < outer; ++i)
            if (operand->nominal.arguments[i] != (XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + i))
                return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "invalid operator owner in library");
    }
    outline->functions[outline->view.function_count++] = (XrHirOutlineFunction){
        .name = {function->name, function->name_length},
        .nominal_owner = identity->nominal_owner,
        .operator_code = code,
        .outline_function = code ? index + 1 : 0,
        .flags = (identity->exported ? XR_HIR_DEF_EXPORTED : 0u) | source_outline_promises(identity->promises) |
            (identity->method_kind == XR_XIR_STATIC_METHOD ? XR_HIR_DEF_STATIC : 0u) |
            (identity->member_access == XR_XIR_MEMBER_PRIVATE ? XR_HIR_DEF_PRIVATE : 0u) |
            (identity->member_access == XR_XIR_MEMBER_PROTECTED ? XR_HIR_DEF_PROTECTED : 0u),
        .constructor = identity->method_kind == XR_XIR_CONSTRUCTOR,
        .receives = offset != 0,
        .rest = identity->promises & XR_XIR_FUNCTION_REST,
        .receiver = (uint8_t)(offset ? xr_xir_declared_parameter_mode(types, function->parameters[0],
            function->consume_parameters, function->consume_parameter_count, 0) : XR_PARAM_READ),
        .type_parameters = generic > outer ? generic - outer : 0,
        .constraints = generic > outer && library->generics[index].constraints ?
            library->generics[index].constraints + outer : NULL,
        .conditions = outer && generic >= outer ? library->generics[index].constraints : NULL,
        .parameters = parameters,
        .parameter_count = count,
        .result = identity->method_kind == XR_XIR_CONSTRUCTOR ? XR_XIR_UNIT : function->result,
        .error = function->error_type};
    return source_request_poll(ctx, NULL);
}
/* What an interface asks for has a signature and no function. */
static bool source_outline_requirement(SourceContext *ctx, SourceOutline *outline, uint32_t declaration,
    uint32_t member) {
    const XrXirTypes *types = outline->library->types;
    const XrXirInterfaceMethod *method = &types->interfaces->declarations[declaration].methods[member];
    const XrXirTypeNode *signature = xr_xir_type_node(types, method->signature);
    const XrXirParameterNames *names = xr_xir_parameter_names_find(outline->library->declarations,
        XR_XIR_PARAMETER_REQUIREMENT, declaration, member);
    if (!signature || signature->kind != XR_XIR_TYPE_CALLABLE)
        return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "library requirement has no signature");
    const uint32_t count = signature->parameter_count;
    XrHirOutlineParameter *parameters = source_alloc(ctx, count ? count : 1, sizeof(*parameters));
    if (!parameters) return false;
    for (uint32_t p = 0; p < count; ++p)
        parameters[p] = (XrHirOutlineParameter){
            .name = source_outline_name(names, p),
            .type = source_outline_declared(types, signature->parameters[p].type),
            .mode = (uint8_t)signature->parameters[p].mode,
            .escaping = signature->parameters[p].escaping};
    outline->functions[outline->view.function_count++] = (XrHirOutlineFunction){
        .name = method->name,
        .interface_owner = declaration + 1,
        .flags = (signature->flags & XR_XIR_CALLABLE_SUSPENDS ? XR_HIR_DEF_SUSPENDS : 0u) |
            (signature->flags & XR_XIR_CALLABLE_MAIN ? XR_HIR_DEF_MAIN :
             signature->flags & XR_XIR_CALLABLE_PINNED ? XR_HIR_DEF_PINNED : 0u),
        .receives = true,
        .rest = signature->flags & XR_XIR_CALLABLE_REST,
        .receiver = (uint8_t)method->receiver,
        .type_parameters = method->own_parameter_count,
        .constraints = method->constraints,
        .parameters = parameters,
        .parameter_count = count,
        .result = signature->result,
        .error = signature->element};
    return source_request_poll(ctx, NULL);
}
static bool source_outline_owns(const SourceOutline *outline, const XrXirInterfaceDeclaration *row) {
    const XrXirLiteral *name = &outline->view.module;
    return row->module.length == name->length && !memcmp(row->module.bytes, name->bytes, name->length);
}
static bool source_outline_functions(SourceContext *ctx, SourceOutline *outline) {
    const XrXirModule *library = outline->library;
    const XrXirInterfaceTable *interfaces = library->types ? library->types->interfaces : NULL;
    uint64_t count = library->function_count;
    for (uint32_t i = 0; interfaces && i < interfaces->count; ++i)
        if (source_outline_owns(outline, &interfaces->declarations[i]))
            count += interfaces->declarations[i].method_count;
    if (count > UINT32_MAX) return source_fail(ctx, NULL, XR_XIR_OVERFLOW, "library declarations are too many");
    outline->functions = source_alloc(ctx, (size_t)count, sizeof(*outline->functions));
    if (!outline->functions) return false;
    outline->view.functions = outline->functions;
    for (uint32_t f = 0; f < library->function_count; ++f) {
        bool visible = false;
        if (!source_outline_visible(ctx, outline, f, &visible) ||
            (visible && !source_outline_function(ctx, outline, f))) return false;
    }
    for (uint32_t i = 0; interfaces && i < interfaces->count; ++i)
        for (uint32_t m = 0; source_outline_owns(outline, &interfaces->declarations[i]) &&
                m < interfaces->declarations[i].method_count; ++m)
            if (!source_outline_requirement(ctx, outline, i, m)) return false;
    return true;
}
/* The constants that the module exports. */
static bool source_outline_values(SourceContext *ctx, SourceOutline *outline, const XrXirSlotFacts *facts) {
    const XrXirDeclarations *declared = outline->library->declarations;
    if (!declared->slot_count) return true;
    if (!facts || facts->count != declared->slot_count)
        return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "library complete slot facts are missing");
    XrHirOutlineValue *values = source_alloc(ctx, declared->slot_count, sizeof(*values));
    if (!values) return false;
    outline->view.values = values;
    for (uint32_t s = 0; s < declared->slot_count; ++s)
        if (declared->slots[s].module == outline->module && !declared->slots[s].mutable && facts->rows[s].exported)
            values[outline->view.value_count++] = (XrHirOutlineValue){
                {facts->rows[s].name, facts->rows[s].name_length}, declared->slots[s].type};
    return source_request_poll(ctx, NULL);
}
/* Which fields of the types have a default. */
static bool source_outline_defaults(SourceContext *ctx, SourceOutline *outline, const XrXirConstruction *construction) {
    const XrXirNominalTable *nominals = outline->library->types ? outline->library->types->nominals : NULL;
    if (!nominals || !nominals->count) return true;
    const uint32_t **defaults = source_alloc(ctx, nominals->count, sizeof(*defaults));
    if (!defaults) return false;
    for (uint32_t n = 0; n < nominals->count; ++n) {
        const XrXirConstructionRow *row = xr_xir_compile_construction_row(construction, n);
        defaults[n] = row && row->field_count == nominals->declarations[n].field_count ? row->field_initializers : NULL;
    }
    outline->view.defaults = defaults;
    return source_request_poll(ctx, NULL);
}
static bool source_tree_outline(SourceContext *ctx, uint32_t module, const XrHirOutline **output) {
    const XrModuleSpec *spec = &ctx->graph->specs[module];
    if (!source_owned_checked(spec)) return true;
    const XrXirModule *library = source_library_module(ctx, module);
    SourceOutline *outline = library ? source_alloc(ctx, 1, sizeof(*outline)) : NULL;
    if (!outline) return false;
    outline->library = library;
    outline->module = source_owned_module(spec);
    const XrXirSourceModule *declared = &library->declarations->modules[outline->module];
    outline->view.types = library->types;
    outline->view.module = (XrXirLiteral){declared->name, declared->name_length};
    outline->view.implementations = library->declarations->implementations;
    const XrXirConstruction *construction = xr_xir_compile_artifact_construction(source_owned_artifact(spec));
    if (!source_outline_functions(ctx, outline) || !source_outline_defaults(ctx, outline, construction) ||
        !source_outline_values(ctx, outline, xr_xir_compile_construction_slots(construction))) return false;
    *output = &outline->view;
    return true;
}
