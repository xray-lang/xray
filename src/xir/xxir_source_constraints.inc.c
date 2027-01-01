/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_constraints.inc.c - Declaration-scoped interface applications
 */
static SourceName *source_interface_name(SourceContext *ctx, SourceNode *node, const char *name,
    uint32_t *binding) {
    if (!name || !*name) return NULL;
    int count = 0;
    SourceGenericParameter **parameters = source_type_parameters(ctx, &count);
    for (int p = 0; p < count; ++p) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return NULL;
        if (source_text_same(ctx, NULL, source_generic_parameter_form(ctx, parameters[p]).name, name)) {
            source_fail(ctx, node, XR_XIR_BAD_TYPE, "interface requirement names a type parameter"); return NULL;
        }
    }
    const char *dot = source_text_find(ctx, name, '.');
    SourceName *symbol = NULL;
    if (dot) {
        size_t length = (size_t)(dot - name);
        char *prefix = source_alloc(ctx, length + 1, 1);
        if (!prefix) return NULL;
        if (!source_copy_bytes(ctx, node, prefix, name, length)) return NULL;
        symbol = visible_name(ctx, prefix);
        if (symbol && symbol->kind == SOURCE_MODULE) symbol = imported_declaration(ctx, symbol, dot + 1);
        else symbol = NULL;
        if (symbol) *binding = symbol->declaration;
    } else {
        symbol = visible_name(ctx, name);
        if (!symbol) symbol=source_prelude_lookup(ctx,name);
        if (symbol) *binding = symbol->declaration;
        if (symbol && symbol->kind == SOURCE_IMPORT) symbol = imported_declaration(ctx, symbol, symbol->imported);
    }
    return symbol && symbol->kind == SOURCE_INTERFACE ? symbol : NULL;
}
static bool source_interface_reference(SourceContext *ctx, const SourceTypeRef *ref,
    uint32_t binding, uint32_t target) {
    const XrHirSpan span = source_type_ref_form(ctx, ref).name_span;
    if (!span.end_line) return true;
    if (!span.line || !span.column || span.end_column <= span.column || span.end_column > INT_MAX || !binding || !target)
        return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "interface reference token is invalid");
    XrXirSourceRange range = {ctx->module, (int)span.line, (int)span.column, (int)span.line, (int)span.end_column};
    /* Constraints can be checked more than once. One written token keeps one
     * binding/target observation, independently of semantic replay. */
    for (uint32_t i = 0; i < ctx->query.reference_count; ++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        const XrXirSourceReference *existing = &ctx->query.references[i];
        if (existing->range.module == range.module && existing->range.line == range.line &&
            existing->range.column == range.column && existing->range.end_line == range.end_line &&
            existing->range.end_column == range.end_column && existing->declaration == binding &&
            existing->target == target && existing->access == XR_XIR_SOURCE_TYPE_USE) return true;
    }
    XrXirSourceReference *record = source_query_reference_slot(ctx);
    if (!record) return false;
    *record = (XrXirSourceReference) {range, binding, target, XR_XIR_SOURCE_TYPE_USE, NULL};
    return source_query_syntax_reference(ctx, range);
}
static bool source_interface_application(SourceContext *ctx, SourceNode *node,
    const SourceTypeRef *ref, XrXirInterfaceApplication *output) {
    if (!ref || (!source_is_type_name(ref) && !source_is_type_with_arguments(ref)) ||
        !source_type_ref_form(ctx, ref).name || (source_is_type_name(ref) && source_type_ref_form(ctx, ref).nchildren) ||
        (source_type_ref_form(ctx, ref).nchildren && !source_type_ref_form(ctx, ref).children))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "interface application requires an explicit named interface");
    uint32_t binding = 0;
    const SourceTypeRef *outside = ctx->type_reference;
    if (ref->row.line) ctx->type_reference = ref;
    SourceName *symbol = source_interface_name(ctx, node, source_type_ref_form(ctx, ref).name, &binding);
    ctx->type_reference = outside;
    if (!symbol) {
        if (ctx->diagnostic.status == XR_XIR_OK && source_text_same(ctx, NULL,
                source_type_ref_form(ctx, ref).name, "Comparable")) {
            const XrHirSpan span = source_type_ref_form(ctx, ref).name_span;
            return source_fail_position(ctx, node, (int)span.line, (int)span.column, XR_XIR_BAD_TYPE,
                "E0351: `Comparable` is a condition for a type parameter. Declare `operator <` and `operator ==`");
        }
        char message[160];
        snprintf(message, sizeof(message), "E0351: there is no interface with this name here: `%.80s`",
            source_type_ref_form(ctx, ref).name);
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, message);
    }
    const XrXirInterfaceDeclaration *declaration = &ctx->interfaces.declarations[symbol->index];
    uint32_t index = symbol->index, target = symbol->declaration;
    uint32_t count = source_type_ref_form(ctx, ref).nchildren;
    if (count != declaration->parameter_count)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "E0357: this interface takes another number of type arguments");
    XrXirType *arguments = count ? source_alloc(ctx, count, sizeof(*arguments)) : NULL;
    if (count && !arguments) return false;
    if (count && !declaration->constraints) return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"interface type binder is missing");
    uint32_t *markers=count ? source_alloc(ctx,count,sizeof(*markers)) : NULL;
    if (count && !markers) return false;
    for (uint32_t a=0;a<count;++a) markers[a]=declaration->constraints[a].markers;
    for (uint32_t a=0;a<count;++a) {
        if (ctx->diagnostic.status!=XR_XIR_OK) return false;
        bool ok=(markers[a] & XR_XIR_CONSTRAINT_ERROR) ?
            source_error_type_ref(ctx,source_type_ref_form(ctx, ref).children[a],&arguments[a]) : source_type(ctx,source_type_ref_form(ctx, ref).children[a],&arguments[a]);
        if (!ok) return false;
        if (arguments[a]==XR_XIR_UNIT || xr_xir_type_is_cell(&ctx->types,arguments[a]))
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"this type cannot be a type argument of an interface");
    }
    source_retire_array(ctx,markers);
    *output = (XrXirInterfaceApplication){index, arguments, count};
    return source_interface_reference(ctx, ref, binding, target);
}
static bool source_constraint_same(SourceContext *ctx,
    const XrXirInterfaceApplication *a, const XrXirInterfaceApplication *b, bool *same) {
    *same = false;
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    if (a->declaration != b->declaration || a->argument_count != b->argument_count) return true;
    for (uint32_t p = 0; p < a->argument_count; ++p) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (a->arguments[p] != b->arguments[p]) return true;
    }
    *same = true; return true;
}
/* Predicate spellings come from the registry. Ordinary visible declarations
 * and parameter bindings win before the builtin category is considered. */
static uint32_t source_builtin_hashable_marker(SourceContext *ctx, const char *name, uint32_t arity) {
    if (arity) return 0;
    return source_text_same(ctx, NULL, name, "Hashable") ? XR_XIR_CONSTRAINT_HASHABLE : 0;
}
static uint32_t source_predicate_marker(SourceContext *ctx, const char *name) {
    if (!name || visible_name(ctx,name)) return 0;
    int count = 0;
    SourceGenericParameter **parameters = source_type_parameters(ctx,&count);
    for (int p = 0; p < count; ++p)
        if (source_text_same(ctx, NULL, source_generic_parameter_form(ctx, parameters[p]).name, name)) return 0;
    if (source_text_same(ctx, NULL, name, "JSON.Encodable"))
        return source_json_namespace_available(ctx) ? XR_XIR_CONSTRAINT_JSON_ENCODABLE : 0;
    if (source_text_same(ctx, NULL, name, "JSON.Decodable"))
        return source_json_namespace_available(ctx) ? XR_XIR_CONSTRAINT_JSON_DECODABLE : 0;
#define XR_XIR_PREDICATE_VALUE_EQUAL XR_XIR_CONSTRAINT_EQUAL
#define XR_XIR_PREDICATE_COMPARABLE XR_XIR_CONSTRAINT_COMPARABLE
#define XR_XIR_PREDICATE_ATOMIC_VALUE XR_XIR_CONSTRAINT_ATOMIC_VALUE
#define XR_XIR_PREDICATE_ATOMIC_NUMBER XR_XIR_CONSTRAINT_ATOMIC_NUMBER
#define XR_XIR_PREDICATE_ATOMIC_BOOLEAN XR_XIR_CONSTRAINT_ATOMIC_BOOLEAN
#define XR_XIR_PREDICATE_COPYABLE XR_XIR_CONSTRAINT_COPYABLE
#define XR_XIR_PREDICATE_INTEGER XR_XIR_CONSTRAINT_INTEGER
#define XR_BUILTIN_PREDICATE(spelling, arity, identity) \
    if (source_text_same(ctx, NULL, name, spelling)) return XR_XIR_PREDICATE_##identity;
#define XR_BUILTIN_IFACE(spelling, arity) \
    if (source_text_same(ctx, NULL, name, spelling)) return source_builtin_hashable_marker(ctx, spelling, arity);
#include "../../stdlib/prelude/builtin_symbols.def"
#undef XR_XIR_PREDICATE_VALUE_EQUAL
#undef XR_XIR_PREDICATE_COMPARABLE
#undef XR_XIR_PREDICATE_ATOMIC_VALUE
#undef XR_XIR_PREDICATE_ATOMIC_NUMBER
#undef XR_XIR_PREDICATE_ATOMIC_BOOLEAN
#undef XR_XIR_PREDICATE_COPYABLE
#undef XR_XIR_PREDICATE_INTEGER
    return 0;
}
static bool source_written_constraints(SourceContext *ctx, SourceNode *node, SourceGenericParameterForm parameter,
    XrXirConstraint *output) {
    if (!parameter.name || !*parameter.name || source_text_same(ctx, NULL, parameter.name, "Sendable") ||
        source_text_same(ctx, NULL, parameter.name, "Error") || parameter.constraint_count > 65536)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "this form of type parameter is not supported");
    XrXirConstraint result = {0};
    XrXirInterfaceApplication *applications = parameter.constraint_count ?
        source_alloc(ctx, (uint32_t)parameter.constraint_count, sizeof(*applications)) : NULL;
    if (parameter.constraint_count && !applications) return false;
    for (int i = 0; i < parameter.constraint_count; ++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        const SourceTypeRef *ref = parameter.constraints[i];
        if (ref && source_is_type_name(ref) && !source_type_ref_form(ctx, ref).nchildren && source_type_ref_form(ctx, ref).name) {
            uint32_t marker = source_text_same(ctx, NULL, source_type_ref_form(ctx, ref).name, "Sendable") ? XR_XIR_CONSTRAINT_SENDABLE :
                source_text_same(ctx, NULL, source_type_ref_form(ctx, ref).name, "Error") ? XR_XIR_CONSTRAINT_ERROR : source_predicate_marker(ctx,source_type_ref_form(ctx, ref).name);
            if (marker) { result.markers |= marker; continue; }
        }
        XrXirInterfaceApplication application = {0};
        if (!source_interface_application(ctx, node, ref, &application)) return false;
        bool duplicate = false;
        for (uint32_t a = 0; a < result.interface_count; ++a) {
            bool same;
            if (!source_constraint_same(ctx, &applications[a], &application, &same)) return false;
            if (same) { duplicate = true; break; }
        }
        if (!duplicate) applications[result.interface_count++] = application;
    }
    result.interfaces = result.interface_count ? applications : NULL;
    *output = result; return true;
}
static bool source_parameter_constraints(SourceContext *ctx, SourceNode *node,
    const SourceGenericParameter *parameter, XrXirConstraint *output) {
    return source_written_constraints(ctx, node, source_generic_parameter_form(ctx, parameter), output);
}
static bool source_constraint_conjunction(SourceContext *ctx, SourceNode *node,
    XrXirConstraint left, XrXirConstraint right, XrXirConstraint *output) {
    if (right.interface_count > UINT32_MAX - left.interface_count)
        return source_fail(ctx,node,XR_XIR_BUDGET,"constraint application count exhausted");
    uint32_t capacity = left.interface_count + right.interface_count;
    XrXirInterfaceApplication *applications = capacity ? source_alloc(ctx,capacity,sizeof(*applications)) : NULL;
    if (capacity && !applications) return false;
    XrXirConstraint result = {0}; result.markers = left.markers | right.markers;
    for (uint32_t i = 0; i < capacity; ++i) {
        const XrXirInterfaceApplication *application = i < left.interface_count ?
            &left.interfaces[i] : &right.interfaces[i - left.interface_count];
        bool duplicate = false;
        for (uint32_t p = 0; p < result.interface_count; ++p) {
            bool same;
            if (!source_constraint_same(ctx,&applications[p],application,&same)) return false;
            if (same) { duplicate = true; break; }
        }
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (!duplicate) applications[result.interface_count++] = *application;
    }
    result.interfaces = result.interface_count ? applications : NULL;
    *output = result; return true;
}
