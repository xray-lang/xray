/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_native.inc.c - Governed native declaration binding in the source owner
 *
 * KEY CONCEPT:
 *   Generated declaration identities grant authority only after lexical lookup.
 */
static const char *source_owned_text(SourceContext *ctx, const char *text) {
    size_t length;
    if (!source_text_length(ctx,NULL,text,&length)) return NULL;
    char *copy = source_alloc(ctx, length + 1, 1);
    return copy && source_copy_bytes(ctx,NULL,copy,text,length+1) ? copy : NULL;
}
static bool source_query_target_selected_reference(SourceContext *ctx, XrXirSourceRange range, XrXirSourceRange selection,
    uint32_t declaration, XrXirSourceAccess access) {
    XrXirSourceReference *record = source_query_reference_slot(ctx);
    if (!record) return false;
    *record = (XrXirSourceReference) {range, declaration, declaration, access, NULL};
    return source_query_syntax_reference(ctx, selection);
}
static bool source_query_target_reference(SourceContext *ctx, XrXirSourceRange range,
    uint32_t declaration, XrXirSourceAccess access) {
    return source_query_target_selected_reference(ctx,range,range,declaration,access);
}
/* A field that a literal or a pattern names. */
static bool source_query_field_reference(SourceContext *ctx, XrNameSpan at, const char *name, uint32_t declaration) {
    size_t length = source_text_size(ctx, name);
    XrXirSourceRange range = {ctx->module, at.line, at.column, at.line, at.column};
    if (at.column > 0 && length <= (size_t) (INT_MAX - at.column)) range.end_column += (int) length;
    return ctx->diagnostic.status == XR_XIR_OK &&
        source_query_target_reference(ctx, range, declaration, XR_XIR_SOURCE_READ);
}
static bool source_query_target_token_reference(SourceContext *ctx, SourceNode *node,
    uint32_t declaration, XrXirSourceAccess access) {
    XrXirSourceRange selection=source_query_token_range(ctx,node);
    return ctx->diagnostic.status==XR_XIR_OK&&source_query_target_selected_reference(ctx,
        source_query_range(ctx,node,NULL),selection,declaration,access);
}
static bool source_native_array_declaration(SourceContext *ctx) {
    if (ctx->array_declaration) return true;
    const XrNativeTypeDeclaration *native = xr_native_declaration_by_id(XR_NATIVE_DECLARATION_ARRAY);
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    if (!source_native_admit(ctx,native)) return false;
    XrXirSourceQueryModule *modules = source_query_append(ctx, ctx->query.modules,
        &ctx->query.module_count, &ctx->query_module_capacity, sizeof(*modules));
    if (!modules) return false;
    ctx->query.modules = modules; ctx->array_module = ctx->query.module_count - 1;
    modules[ctx->array_module] = (XrXirSourceQueryModule) {
        native->identity, native->source_path, native->source_fingerprint};
    SourceName symbol = {0}; symbol.name = source_owned_text(ctx, native->name);
    if (!symbol.name) return false;
    XrXirSourceRange range = {ctx->array_module, (int) native->line, (int) native->column,
        (int) native->line, (int) (native->column + source_text_size(ctx, native->name))};
    if (!source_query_declare(ctx, &symbol, XR_XIR_SOURCE_TYPE, 0, range)) return false;
    ctx->array_declaration = symbol.declaration;
    XrXirSourceDeclaration *record = (XrXirSourceDeclaration *) &ctx->query.declarations[symbol.declaration - 1];
    record->native_identity = native->id; record->exported = true;
    record->generic_parameter_count = 1;
    record->generic_constraints = source_alloc(ctx, 1, sizeof(*record->generic_constraints));
    if (!record->generic_constraints) return false;
    symbol = (SourceName) {0}; symbol.name = source_owned_text(ctx, native->parameter_names[0]);
    if (!symbol.name) return false;
    if (!source_query_declare(ctx, &symbol, XR_XIR_SOURCE_TYPE_PARAMETER, ctx->array_declaration,
        (XrXirSourceRange) {ctx->array_module, 0, 0, 0, 0})) return false;
    record = (XrXirSourceDeclaration *) &ctx->query.declarations[symbol.declaration - 1];
    record->type = (XrXirSourceType) {(XrXirType) XR_XIR_TYPE_PARAMETER_BASE, ctx->array_declaration, true};
    return true;
}
static bool source_array_element_type(SourceContext *ctx, XrXirType element, XrXirType *type) {
    XrXirDeclarations declarations;
    XrXirModule module = source_module_view(ctx,&declarations);
    XrXirStatus status;
    if (ctx->type_scope.active) {
        SourceNode *node = ctx->type_scope.node;
        const char *name = source_item(ctx, node) == XR_HIR_DEF_INTERFACE ? source_interface_decl_form(ctx, node).name :
            source_item(ctx, node) == XR_HIR_DEF_CLASS ? source_class_decl_form(ctx, node).name :
            source_item(ctx, node) == XR_HIR_DEF_STRUCT ? source_class_decl_form(ctx, node).name :
            source_item(ctx, node) == XR_HIR_DEF_ENUM ? source_enum_decl_form(ctx, node).name : NULL;
        SourceName *owner = name ? find_name(ctx, ctx->names[ctx->module], name) : NULL;
        if (!owner || owner->node != node || (owner->kind != SOURCE_INTERFACE && owner->kind != SOURCE_NOMINAL))
            return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"type scope has no authentic declaration owner");
        uint32_t count = owner->kind == SOURCE_INTERFACE ? ctx->interfaces.declarations[owner->index].parameter_count :
            ctx->nominals.declarations[owner->index].parameter_count;
        if (ctx->type_scope.interface_member) {
            uint32_t member = ctx->type_scope.interface_member - 1;
            if (owner->kind != SOURCE_INTERFACE || member >= (uint32_t)source_interface_decl_form(ctx, node).method_count)
                return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"type scope method owner is invalid");
            SourceNode *method = source_interface_decl_form(ctx, node).methods[member];
            if (!method || !source_is_interface_method(ctx, method) || source_interface_method_form(ctx, method).type_param_count < 0 ||
                (uint32_t)source_interface_method_form(ctx, method).type_param_count > 65536 - count)
                return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"type scope method parameters are invalid");
            count += (uint32_t)source_interface_method_form(ctx, method).type_param_count;
        }
        status = element != XR_XIR_UNIT && !xr_xir_type_is_cell(&ctx->types,element) &&
            xr_xir_type_span(&ctx->types,element) <= count ? XR_XIR_OK : XR_XIR_BAD_TYPE;
        /* This is declaration construction only. The complete module discharges
         * nested type obligations after all explicit implementations are bound. */
    } else if (ctx->declarations_building) {
        if (ctx->function >= ctx->function_count || !ctx->generics)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"function type declaration context is missing");
        uint32_t count = ctx->generics[ctx->function].parameter_count;
        status = element == XR_XIR_UNIT || xr_xir_type_is_cell(&ctx->types,element) ? XR_XIR_BAD_TYPE :
            xr_xir_compile_type_expression_shape(&ctx->compile, &ctx->types, element, count);
        /* Explicit implementations are bound after every signature exists.
         * Module constraint verification must discharge this use before bodies. */
    } else {
        if (!source_applied_fields(ctx)) return false;
        module = source_module_view(ctx, &declarations);
        XrXirProofContext context = {&module,{XR_XIR_CONTEXT_FUNCTION,ctx->function,0}};
        status = xr_xir_compile_type_use_verify(&ctx->compile, &context, element);
        if (status == XR_XIR_OK) status = xr_xir_compile_type_access(&ctx->compile, &module, ctx->function, element);
    }
    if (status != XR_XIR_OK)
        return source_fail(ctx, NULL, status, "Array element must be a copyable storable type in this declaration");
    return source_intern_type(ctx, (XrXirTypeNode) {XR_XIR_TYPE_ARRAY, element, NULL, 0, XR_XIR_UNIT, 0, 0, {0}}, type);
}
static SourceName *source_prelude_name(SourceContext *ctx,const char *name);
/* The type that a native declaration writes, in the parameters of its own
 * receiver. The receiver of an integer method stands for i64, which is the
 * type that declares it; each call records its own. */
static bool source_native_shape_type(SourceContext *ctx, uint32_t shape, XrXirType *type) {
    const XrNativeShape *row = xr_native_shape(shape);
    XrXirCallableParameter *fields = NULL;
    XrXirType parts[XR_NATIVE_SHAPE_PARTS] = {0};
    if (ctx->depth >= 128) return source_fail(ctx, NULL, XR_XIR_BUDGET, "source type depth exhausted");
    ++ctx->depth;
    for (uint32_t p = 0; p < row->count; ++p)
        if (!source_native_shape_type(ctx, row->parts[p], &parts[p])) { --ctx->depth; return false; }
    --ctx->depth;
    switch (row->kind) {
    case XR_NATIVE_SHAPE_UNIT: *type = XR_XIR_UNIT; return true;
    case XR_NATIVE_SHAPE_NEVER: *type = XR_XIR_NEVER; return true;
    case XR_NATIVE_SHAPE_BOOL: *type = XR_XIR_BOOL; return true;
    case XR_NATIVE_SHAPE_SELF: case XR_NATIVE_SHAPE_I64: *type = XR_XIR_I64; return true;
    case XR_NATIVE_SHAPE_U8: *type = XR_XIR_U8; return true;
    case XR_NATIVE_SHAPE_U32: *type = XR_XIR_U32; return true;
    case XR_NATIVE_SHAPE_F64: *type = XR_XIR_F64; return true;
    case XR_NATIVE_SHAPE_RUNE: *type = XR_XIR_RUNE; return true;
    case XR_NATIVE_SHAPE_STRING: *type = XR_XIR_STRING; return true;
    case XR_NATIVE_SHAPE_PARAMETER: *type = (XrXirType)(XR_XIR_TYPE_PARAMETER_BASE + row->detail); return true;
    case XR_NATIVE_SHAPE_NULLABLE: return source_nullable_type(ctx, parts[0], type);
    case XR_NATIVE_SHAPE_TUPLE:
        fields = source_alloc(ctx, row->count, sizeof(*fields));
        if (!fields) return false;
        for (uint32_t p = 0; p < row->count; ++p) fields[p].type = parts[p];
        return source_hir_tuple_type(ctx, fields, row->count, type);
    case XR_NATIVE_SHAPE_NAMED: {
        SourceName *symbol = source_prelude_name(ctx, row->name);
        if (!symbol || symbol->kind != SOURCE_NOMINAL)
            return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "native declaration names a type outside this module's authority");
        if (!row->count) { *type = symbol->type; return true; }
        XrXirType *arguments = source_alloc(ctx, row->count, sizeof(*arguments));
        if (!arguments) return false;
        for (uint32_t p = 0; p < row->count; ++p) arguments[p] = parts[p];
        return source_intern_type(ctx, (XrXirTypeNode){.kind = XR_XIR_TYPE_NOMINAL,
            .nominal = {symbol->index, arguments, row->count, NULL, 0}}, type);
    }
    default: return source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "native declaration has a type that a query cannot show");
    }
}
static bool source_native_shape(SourceContext *ctx, uint32_t parent, uint32_t shape, XrXirSourceType *output) {
    XrXirType type = XR_XIR_UNIT;
    if (!source_native_shape_type(ctx, shape, &type)) return false;
    *output = (XrXirSourceType){type, xr_xir_type_span(&ctx->types, type) ? parent : 0, true};
    return true;
}
static bool source_native_type_shadowed(SourceContext *ctx, const char *name) {
    if (find_name(ctx, ctx->locals, name) || find_name(ctx, ctx->names[ctx->module], name) ||
        source_history_name(ctx,name)) return true;
    int count;
    SourceGenericParameter **parameters = source_type_parameters(ctx, &count);
    for (int i = 0; i < count; ++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return true;
        if (source_text_same(ctx, NULL, name, source_generic_parameter_form(ctx, parameters[i]).name)) return true;
    }
    /* A declaration counts from the first line of its module on, before the
     * construction has loaded it. Those of a checked module are all loaded. */
    if (!name || ctx->module >= ctx->tree->view.module_count) return false;
    const XrHirDefId declared = xr_hir_tree_find(ctx->tree->tree, ctx->tree->view.modules[ctx->module].definition,
        name, source_text_size(ctx, name));
    if (!declared) return false;
    /* A forwarded export is not visible here, and a native name is what this asks about. */
    const XrHirDefinition *definition = &ctx->tree->view.definitions[declared - 1];
    return definition->kind != XR_HIR_DEF_NATIVE && !(definition->flags & XR_HIR_DEF_FORWARD);
}
#define SOURCE_INTERFACE_AS_TYPE "an interface cannot be the type of a value yet; use it as a constraint"
#define SOURCE_TYPE_ARGUMENTS_MISSING "E0357: this generic type needs its type arguments here"
#define SOURCE_TYPE_ARGUMENTS_COUNT "E0357: this type takes another number of type arguments"
/* A built-in generic type whose arguments do not fit, or whose name another
 * declaration took. */
static bool source_builtin_shape_refused(SourceContext *ctx, SourceTypeRef *ref, int least, int most,
    const char *taken) {
    const int count = source_type_ref_form(ctx, ref).nchildren;
    return source_fail(ctx, NULL, XR_XIR_BAD_TYPE,
        count < least || count > most ? SOURCE_TYPE_ARGUMENTS_COUNT : taken);
}
static bool source_native_array_type(SourceContext *ctx, SourceTypeRef *ref, XrXirType *type) {
    const XrNativeTypeDeclaration *native = source_native_find(ctx,source_type_ref_form(ctx, ref).name);
    if (!native || native->id != XR_NATIVE_DECLARATION_ARRAY || (source_type_ref_form(ctx, ref).nchildren < 0 || (uint32_t)source_type_ref_form(ctx, ref).nchildren != native->parameter_count) ||
        !source_type_ref_form(ctx, ref).children || source_native_type_shadowed(ctx, source_type_ref_form(ctx, ref).name))
        return source_builtin_shape_refused(ctx, ref, 1, 1, "this name does not stand for the built-in Array here");
    if (ctx->depth >= 128) return source_fail(ctx, NULL, XR_XIR_BUDGET, "source type depth exhausted");
    ++ctx->depth;
    XrXirType element;
    bool ok = source_type(ctx, source_type_ref_form(ctx, ref).children[0], &element);
    --ctx->depth;
    if (!ok || !source_array_element_type(ctx, element, type) || !source_native_array_declaration(ctx)) return false;
    XrXirSourceRange range = {ctx->module, source_type_ref_form(ctx, ref).line, source_type_ref_form(ctx, ref).column, source_type_ref_form(ctx, ref).line, 0};
    if (range.column > 0 && source_text_size(ctx, source_type_ref_form(ctx, ref).name) <= (size_t) (INT_MAX - range.column))
        range.end_column = range.column + (int) source_text_size(ctx, source_type_ref_form(ctx, ref).name);
    return source_query_target_reference(ctx, range, ctx->array_declaration, XR_XIR_SOURCE_TYPE_USE);
}
