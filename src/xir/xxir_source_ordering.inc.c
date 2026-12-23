/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_ordering.inc.c - Governed enum source in the ordinary checking graph
 *
 * KEY CONCEPT:
 *   Discovery only adds source; ordinary lookup and declaration proof grant authority.
 */
#include "xxir_prelude_source.h"
#include "xxir_library_json_types.inc.c"
static const XrXirModule *source_library_module(SourceContext *ctx,uint32_t module);
static const XrXirModule *source_owned_module_view(SourceContext *ctx,uint32_t module);
typedef enum SourceDiscoveryKind {
    SOURCE_DISCOVER_PRELUDE, SOURCE_DISCOVER_PATH, SOURCE_DISCOVER_JSON
} SourceDiscoveryKind;
enum {
    SOURCE_JSON_TYPES = 1,
    SOURCE_JSON_SYNTAX = 2,
    SOURCE_JSON_INSPECTION = 4,
    SOURCE_JSON_PARSE = 8,
    SOURCE_JSON_DYNAMIC = 16,
    SOURCE_JSON_ENCODE = 32,
    SOURCE_JSON_REQUIRE = 64,
    SOURCE_JSON_EDIT = 128,
    SOURCE_JSON_MERGE = 256,
    SOURCE_JSON_REST = 512,
    SOURCE_JSON_OWNERS = SOURCE_JSON_TYPES | SOURCE_JSON_SYNTAX | SOURCE_JSON_INSPECTION |
        SOURCE_JSON_PARSE | SOURCE_JSON_DYNAMIC | SOURCE_JSON_ENCODE | SOURCE_JSON_REQUIRE | SOURCE_JSON_EDIT | SOURCE_JSON_MERGE | SOURCE_JSON_REST,
};
typedef struct SourcePreludeScan {
    SourceContext *ctx;
    uint32_t depth;
    bool needed;
    SourceDiscoveryKind kind;
    unsigned json_owners;
    bool json_decodable_scope;
    const SourceNode *hidden; /* A body whose names hide the ones looked for. */
    SourceNode *const *hidden_arguments; /* Those of a base call, with the body of its constructor. */
    int hidden_argument_count;
    /* The module declares its own top-level produce or merge, so the word
     * names that declaration rather than the stream built-in. */
    bool produce_shadowed, merge_shadowed;
} SourcePreludeScan;
static bool source_scoped_type_scan(SourceNode *, void *);
static bool source_prelude_class_name(SourceContext *ctx,SourceNode *node,const char *name) {
    return source_text_same(ctx,node,name,"Range") || source_text_same(ctx,node,name,"ContextKey") ||
        source_text_same(ctx,node,name,"Context");
}
static bool source_prelude_word(SourcePreludeScan *scan,const char *name) {
    if (!name) return true;
    if (scan->kind == SOURCE_DISCOVER_JSON) {
        if (!strncmp(name, "JSON.", 5)) {
            if (source_json_nominal_name(scan->ctx, name + 5)) scan->json_owners |= SOURCE_JSON_TYPES;
            if (source_text_same(scan->ctx, NULL, name + 5, "Decodable")) scan->json_decodable_scope = true;
        }
        scan->needed = scan->json_owners == SOURCE_JSON_OWNERS;
        return scan->ctx->diagnostic.status==XR_XIR_OK;
    }
    if(scan->kind == SOURCE_DISCOVER_PATH){scan->needed=source_text_same(scan->ctx,NULL,name,"Path");return scan->ctx->diagnostic.status==XR_XIR_OK;}
    if (source_text_same(scan->ctx,NULL,name,"Atomic") || source_text_same(scan->ctx,NULL,name,"Channel") ||
        (!scan->produce_shadowed && source_text_same(scan->ctx,NULL,name,"produce")) ||
        (!scan->merge_shadowed && source_text_same(scan->ctx,NULL,name,"merge")) ||
        source_prelude_class_name(scan->ctx,NULL,name) || source_text_same(scan->ctx,NULL,name,"Stringable") ||
        source_text_same(scan->ctx,NULL,name,"Task"))
        scan->needed=true;
    for (uint32_t e=0;e<xir_prelude_source.enum_count && !scan->needed;++e) {
        if (!((scan->ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (source_text_same(scan->ctx,NULL,name,xir_prelude_source.enums[e].name)) scan->needed=true;
    }
    return scan->ctx->diagnostic.status==XR_XIR_OK;
}
static bool source_prelude_ref(SourcePreludeScan *scan,const SourceTypeRef *ref) {
    if (!ref || scan->needed) return true;
    if (source_type_ref_form(scan->ctx, ref).nchildren < 0) return source_fail(scan->ctx,NULL,XR_XIR_BAD_TYPE,"source type child count is negative");
    if (!((scan->ctx)->diagnostic.status == XR_XIR_OK)) return false;
    if (scan->depth==128) return source_fail(scan->ctx,NULL,XR_XIR_BUDGET,"native source discovery depth exhausted");
    if (!source_prelude_word(scan,source_type_ref_form(scan->ctx, ref).name)) return false;
    ++scan->depth;
    bool ok=source_prelude_ref(scan,source_type_ref_form(scan->ctx, ref).throws_clause.type);
    for (uint32_t i=0;i<(uint32_t)source_type_ref_form(scan->ctx, ref).nchildren && ok && !scan->needed;++i) {
        if (!source_type_ref_form(scan->ctx, ref).children) ok=source_fail(scan->ctx,NULL,XR_XIR_BAD_TYPE,"source type children are missing");
        else ok=source_prelude_ref(scan,source_type_ref_form(scan->ctx, ref).children[i]);
    }
    --scan->depth;return ok;
}
static bool source_prelude_refs(SourcePreludeScan *scan,SourceTypeRef **refs,int count) {
    if (count<0 || (count && !refs)) return source_fail(scan->ctx,NULL,XR_XIR_BAD_TYPE,"source type list is malformed");
    for (int i=0;i<count && !scan->needed;++i)
        if (!source_prelude_ref(scan,refs[i])) return false;
    return true;
}
static bool source_prelude_params(SourcePreludeScan *scan,SourceParameter **params,int count) {
    if (count<0 || (count && !params)) return source_fail(scan->ctx,NULL,XR_XIR_BAD_TYPE,"source parameter list is malformed");
    for (int i=0;i<count && !scan->needed;++i)
        if (!((scan->ctx)->diagnostic.status == XR_XIR_OK) || !params[i] || !source_prelude_ref(scan,source_parameter_form(scan->ctx, params[i]).type)) return false;
    return true;
}
static bool source_prelude_generics(SourcePreludeScan *scan,SourceGenericParameter **params,int count) {
    if (count<0 || (count && !params)) return source_fail(scan->ctx,NULL,XR_XIR_BAD_TYPE,"source generic list is malformed");
    for (int i=0;i<count && !scan->needed;++i) {
        if (!((scan->ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (!params[i]) return source_fail(scan->ctx,NULL,XR_XIR_BAD_TYPE,"source generic parameter is missing");
        if (!source_prelude_refs(scan,source_generic_parameter_form(scan->ctx, params[i]).constraints,source_generic_parameter_form(scan->ctx, params[i]).constraint_count)) return false;
    }
    return true;
}
static bool source_prelude_conditions(SourcePreludeScan *scan,SourceNode *node) {
    const SourceMethodDeclForm method=source_method_decl_form(scan->ctx, node);
    for (int i=0;i<method.condition_count && !scan->needed;++i) {
        const SourceGenericParameterForm condition=source_condition_form(scan->ctx,method.conditions[i]);
        if (!source_prelude_refs(scan,condition.constraints,condition.constraint_count)) return false;
    }
    return true;
}
static bool source_prelude_signature(SourcePreludeScan *scan,SourceNode *node) {
    switch (source_form(scan->ctx, node)) {
    case AST_VAR_DECL:case AST_CONST_DECL:return source_prelude_ref(scan,source_var_decl_form(scan->ctx, node).type_annotation);
    case AST_FIELD_DECL:return source_prelude_ref(scan,source_field_decl_form(scan->ctx, node).field_type);
    case AST_FUNCTION_DECL:case AST_FUNCTION_EXPR:
        return source_prelude_generics(scan,source_function_decl_form(scan->ctx, node).type_params,source_function_decl_form(scan->ctx, node).type_param_count) &&
            source_prelude_ref(scan,source_function_decl_form(scan->ctx, node).return_type) &&
            source_prelude_params(scan,source_function_decl_form(scan->ctx, node).params,source_function_decl_form(scan->ctx, node).param_count) &&
            source_prelude_ref(scan,source_function_decl_form(scan->ctx, node).throws_clause.type);
    case AST_METHOD_DECL:
        return source_prelude_generics(scan,source_method_decl_form(scan->ctx, node).type_params,source_method_decl_form(scan->ctx, node).type_param_count) &&
            source_prelude_conditions(scan,node) &&
            source_prelude_ref(scan,source_method_decl_form(scan->ctx, node).return_type) &&
            source_prelude_params(scan,source_method_decl_form(scan->ctx, node).params,source_method_decl_form(scan->ctx, node).param_count) &&
            source_prelude_ref(scan,source_method_decl_form(scan->ctx, node).throws_clause.type);
    case AST_INTERFACE_METHOD:
        return source_prelude_generics(scan,source_interface_method_form(scan->ctx, node).type_params,source_interface_method_form(scan->ctx, node).type_param_count) &&
            source_prelude_ref(scan,source_interface_method_form(scan->ctx, node).return_type) &&
            source_prelude_params(scan,source_interface_method_form(scan->ctx, node).params,source_interface_method_form(scan->ctx, node).param_count) &&
            source_prelude_ref(scan,source_interface_method_form(scan->ctx, node).throws_clause.type);
    case AST_CLASS_DECL:case AST_STRUCT_DECL:case AST_UNION_DECL:
        return source_prelude_generics(scan,source_class_decl_form(scan->ctx, node).type_params,source_class_decl_form(scan->ctx, node).type_param_count) &&
            source_prelude_refs(scan,source_class_decl_form(scan->ctx, node).interfaces,source_class_decl_form(scan->ctx, node).interface_count);
    case AST_INTERFACE_DECL:
        return source_prelude_generics(scan,source_interface_decl_form(scan->ctx, node).type_params,source_interface_decl_form(scan->ctx, node).type_param_count) &&
            source_prelude_refs(scan,source_interface_decl_form(scan->ctx, node).extends,source_interface_decl_form(scan->ctx, node).extends_count);
    case AST_ENUM_DECL:
        return source_prelude_generics(scan,source_enum_decl_form(scan->ctx, node).type_params,source_enum_decl_form(scan->ctx, node).type_param_count) &&
            source_prelude_refs(scan,source_enum_decl_form(scan->ctx, node).interfaces,source_enum_decl_form(scan->ctx, node).interface_count);
    case AST_STRUCT_LITERAL:return source_prelude_refs(scan,source_struct_literal_form(scan->ctx, node).type_args,source_struct_literal_form(scan->ctx, node).type_arg_count);
    case AST_INTERFACE_PROPERTY:return source_prelude_ref(scan,source_interface_property_form(scan->ctx, node).prop_type);
    case AST_CALL_EXPR:return source_prelude_refs(scan,source_call_expr_form(scan->ctx, node).type_args,source_call_expr_form(scan->ctx, node).type_arg_count);
    case AST_FUNCTION_REF:return source_prelude_refs(scan,source_function_ref_form(scan->ctx, node).type_args,source_function_ref_form(scan->ctx, node).type_arg_count);
    case AST_NEW_EXPR:
        return (scan->kind != SOURCE_DISCOVER_PRELUDE || source_prelude_word(scan,source_new_expr_form(scan->ctx, node).class_name)) &&
            source_prelude_refs(scan,source_new_expr_form(scan->ctx, node).type_args,source_new_expr_form(scan->ctx, node).type_arg_count);
    case AST_PATTERN_TYPE:return source_prelude_ref(scan,source_pattern_type_form(scan->ctx, node).type);
    case AST_IS_EXPR:return source_prelude_ref(scan,source_is_expr_form(scan->ctx, node).type);
    case AST_AS_EXPR:return source_prelude_ref(scan,source_as_expr_form(scan->ctx, node).type);
    case AST_ENUM_MEMBER: {
        const SourceEnumMemberForm variant=source_enum_member_form(scan->ctx, node);
        for (int i=0;i<variant.payload_count && !scan->needed;++i)
            if (!source_prelude_ref(scan,source_written_type(scan->ctx,variant.payload[i].type))) return false;
        return true;
    }
    case AST_FOR_IN_STMT:return source_prelude_ref(scan,source_for_in_stmt_form(scan->ctx, node).item_type);
    case AST_TYPE_ALIAS:return source_prelude_generics(scan,source_type_alias_form(scan->ctx, node).type_params,source_type_alias_form(scan->ctx, node).type_param_count) &&
        source_prelude_ref(scan,source_type_alias_form(scan->ctx, node).resolved_type);
    case AST_TRY_CATCH:
        if (source_try_catch_form(scan->ctx, node).catch_count < 0 ||
            (source_try_catch_form(scan->ctx, node).catch_count && !source_try_catch_form(scan->ctx, node).catch_clauses))
            return source_fail(scan->ctx,node,XR_XIR_BAD_STRUCTURE,"catch discovery inventory is malformed");
        for (int i=0;i<source_try_catch_form(scan->ctx, node).catch_count && !scan->needed;++i) {
            SourceCatchClause *clause=source_try_catch_form(scan->ctx, node).catch_clauses[i];
            if (!((scan->ctx)->diagnostic.status == XR_XIR_OK)) return false;
            if (!clause) return source_fail(scan->ctx,node,XR_XIR_BAD_STRUCTURE,"catch discovery clause is missing");
            if (!source_prelude_ref(scan,source_catch_clause_form(scan->ctx, clause).type)) return false;
        }
        return true;
    default:return true;
    }
}
static bool source_prelude_scan(SourceNode *node,void *pointer) {
    SourcePreludeScan *scan=pointer;
    if (!node || scan->needed) return true;
    if (!((scan->ctx)->diagnostic.status == XR_XIR_OK)) return false;
    if (scan->depth==128) return source_fail(scan->ctx,node,XR_XIR_BUDGET,"native source discovery depth exhausted");
    if (scan->kind==SOURCE_DISCOVER_PRELUDE) {
        if (source_form(scan->ctx, node)==AST_FUNCTION_DECL && source_function_decl_form(scan->ctx, node).attr_count && !source_function_decl_form(scan->ctx, node).native)
            scan->needed=true;
        if (source_form(scan->ctx, node)==AST_VARIABLE) {
            const char *name=source_variable_form(scan->ctx, node).name;
            const XrCoreIntrinsicDesc *intrinsic=xr_core_intrinsic_by_source_name(name,source_text_size(scan->ctx,name));
            if (intrinsic && intrinsic->category==XR_CORE_INTRINSIC_CATEGORY_ASSERTION) scan->needed=true;
        }
    }
    if (source_form(scan->ctx, node)==AST_VARIABLE && !source_prelude_word(scan,source_variable_form(scan->ctx, node).name)) return false;
    if (!source_prelude_signature(scan,node)) return false;
    /* An inferred Task receiver can use an outcome without naming TaskResult.
     * Attach its owner here. Member resolution still checks the actual receiver. */
    if (source_form(scan->ctx, node)==AST_CALL_EXPR && !source_call_expr_form(scan->ctx, node).arg_count) {
        const SourceNode *callee=source_call_expr_form(scan->ctx, node).callee;
        if (callee && source_form(scan->ctx, callee)==AST_MEMBER_ACCESS) {
            const XrNativeTypeDeclaration *task=xr_native_declaration_by_id(XR_NATIVE_DECLARATION_TASK);
            const XrNativeMemberDeclaration *member=source_native_member(scan->ctx,task,source_member_access_form(scan->ctx, callee).name);
            if (member && (member->operation==XR_NATIVE_OPERATION_TASK_AWAIT_RESULT || member->operation==XR_NATIVE_OPERATION_TASK_POLL))
                scan->needed=true;
        }
    }
    if (source_form(scan->ctx, node)==AST_RANGE || source_form(scan->ctx, node)==AST_AWAIT_EXPR || source_form(scan->ctx, node)==AST_PROVIDE_BLOCK) scan->needed=true;
    if (source_form(scan->ctx, node)==AST_MEMBER_ACCESS &&
        source_text_same(scan->ctx,node,source_member_access_form(scan->ctx, node).name,"fromUtf8"))
        scan->needed=true;
    if (source_form(scan->ctx, node)==AST_MEMBER_ACCESS) for (uint32_t p=0;p<SOURCE_STRING_PATTERNS;++p)
        if (source_text_same(scan->ctx,node,source_member_access_form(scan->ctx, node).name,source_string_patterns[p].name)) scan->needed=true;
    if (source_form(scan->ctx, node)==AST_MEMBER_ACCESS && source_text_same(scan->ctx,node,source_member_access_form(scan->ctx, node).name,"parse") &&
        source_decimal_spelling(scan->ctx,node)!=XR_XIR_UNIT) scan->needed=true;
    ++scan->depth;
    bool ok;
    if (source_form(scan->ctx, node)==AST_FOR_IN_STMT && source_for_in_stmt_form(scan->ctx, node).collection &&
        source_form(scan->ctx, source_for_in_stmt_form(scan->ctx, node).collection)==AST_RANGE) {
        SourceRangeForm range = source_range_form(scan->ctx, source_for_in_stmt_form(scan->ctx, node).collection);
        ok=source_prelude_scan(range.start,scan) && source_prelude_scan(range.end,scan) &&
            source_prelude_scan(source_for_in_stmt_form(scan->ctx, node).body,scan);
    } else ok=source_each_child(scan->ctx, node,source_prelude_scan,scan);
    --scan->depth;
    return ok || source_fail(scan->ctx,node,XR_XIR_BAD_STRUCTURE,"unknown source discovery syntax");
}
static bool source_json_enum_syntax(SourceContext *ctx, const SourceNode *declaration,
    const XirPreludeEnum *expected) {
    if (!declaration || source_form(ctx, declaration) != AST_ENUM_DECL || !source_is_exported(ctx, declaration)) return false;
    SourceEnumDeclForm enumeration = source_enum_decl_form(ctx, declaration);
    if (!source_text_same(ctx, NULL, enumeration.name, expected->name) ||
        enumeration.type_param_count || enumeration.interface_count || enumeration.method_count ||
        enumeration.attr_count || !enumeration.members ||
        enumeration.member_count != (int)expected->variant_count)
        return false;
    for (int i = 0; i < enumeration.member_count; ++i) {
        const SourceNode *variant = enumeration.members[i];
        if (!variant || source_form(ctx, variant) != AST_ENUM_MEMBER || source_enum_member_form(ctx, variant).payload_count ||
            !source_text_same(ctx, NULL, source_enum_member_form(ctx, variant).name, expected->variants[i])) return false;
    }
    return true;
}

static bool source_json_with_rest_field(SourceContext *ctx, const SourceNode *node,
    const char *name, bool parameter, const char *type) {
    if (!node || source_form(ctx, node) != AST_FIELD_DECL) return false;
    SourceFieldDeclForm field = source_field_decl_form(ctx, node);
    const SourceTypeRef *annotation = field.field_type;
    return !field.is_private && !field.is_protected && !field.is_static && !field.is_final &&
        !field.is_const && !field.is_flexible && !field.is_weak && !field.initializer &&
        source_text_same(ctx, NULL, field.name, name) && annotation && annotation->row.kind == XR_HIR_SYNTAX_NAMED &&
        source_names_parameter(ctx, annotation) == parameter && !annotation->row.count && source_text_same(ctx, NULL, source_type_ref_form(ctx, annotation).name, type);
}

static bool source_json_with_rest_syntax(SourceContext *ctx, const SourceNode *declaration) {
    if (!declaration || source_form(ctx, declaration) != AST_STRUCT_DECL || !source_is_exported(ctx, declaration)) return false;
    SourceClassDeclForm record = source_class_decl_form(ctx, declaration);
    if (!source_text_same(ctx, NULL, record.name, "WithRest") || record.type_param_count != 1 ||
        !record.type_params || !record.type_params[0] || source_generic_parameter_form(ctx, record.type_params[0]).constraint_count ||
        !source_text_same(ctx, NULL, source_generic_parameter_form(ctx, record.type_params[0]).name, "T") ||
        record.field_count != 2 || !record.fields || record.method_count || record.interface_count ||
        record.super_name || record.super_module || record.is_packed ||
        record.explicit_align || record.attr_count)
        return false;
    return source_json_with_rest_field(ctx, record.fields[0], "value", true, "T") &&
        source_json_with_rest_field(ctx, record.fields[1], "rest", false, "JSON.Object");
}

/* Borrowed AST input owns the syntax; its supplied text is only diagnostic provenance. */
static bool source_json_types_syntax(SourceContext *ctx, uint32_t module) {
    const XrModuleSpec *spec = &ctx->graph->specs[module];
    if (!spec->ast_borrowed)
        return source_text_same(ctx, NULL, spec->source_text, xir_json_types_source);
    const SourceNode *program = source_module_root(ctx, module);
    const int count = (int)(sizeof(xir_json_enums) / sizeof(*xir_json_enums));
    if (!program || source_form(ctx, program) != AST_PROGRAM || source_program_form(ctx, program).count != count + 1 ||
        !source_program_form(ctx, program).statements) return false;
    for (int i = 0; i < count; ++i) {
        if (!source_json_enum_syntax(ctx, source_program_form(ctx, program).statements[i], &xir_json_enums[i])) return false;
    }
    return source_json_with_rest_syntax(ctx, source_program_form(ctx, program).statements[count]);
}

static bool source_attach_json_owner(SourceContext *ctx, const unsigned *consumers, uint32_t count,
    unsigned flag, int index, const char *logical, const char *canonical, const char *source, uint32_t *owner_module) {
    XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_STDLIB, "json", NULL};
    XrModuleStatus status = XR_MODULE_OK;
    /* Checked history has durable declaration identities outside the resolver's
     * file index. Reuse its published owner when a later generation needs it. */
    if (index < 0) {
        for (int i = 0; i < ctx->graph->spec_count; ++i) {
            if (!source_request_poll(ctx, NULL)) return false;
            if (!source_text_same(ctx, NULL, ctx->graph->specs[i].canonical, canonical)) continue;
            if (index >= 0) return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "JSON namespace owner is ambiguous");
            index = i;
        }
        if (ctx->diagnostic.status != XR_XIR_OK) return false;
    }
    if (index < 0)
        status = xr_compile_module_graph_include_catalog_logical(ctx->graph, &authority, logical, &index);
    if (status != XR_MODULE_OK) return source_module_fail(ctx, NULL, status, "JSON namespace owner lookup failed");
    if (index < 0) {
        char *error = NULL;
        status = source ? xr_compile_module_graph_include_logical_source(ctx->graph, &authority, logical, NULL, source, &error) :
            xr_compile_module_graph_include_stdlib_source(ctx->graph, authority.namespace_id, logical, &error);
        if (status != XR_MODULE_OK) source_module_fail(ctx, NULL, status, error ? error : "JSON namespace source discovery failed");
        xr_compile_resources_free(error);
        if (status != XR_MODULE_OK) return false;
        status = xr_compile_module_graph_find(ctx->graph, canonical, &index);
    }
    if (status != XR_MODULE_OK || index < 0)
        return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "JSON namespace owner is missing");
    const XrModuleSpec *spec = &ctx->graph->specs[index];
    if (spec->representation != XR_MODULE_CHECKED_HISTORY &&
        (spec->authority.kind != XR_MODULE_IDENTITY_STDLIB ||
        !source_text_same(ctx, NULL, spec->authority.namespace_id, "json") ||
        !source_text_same(ctx, NULL, spec->logical_path, logical)))
        return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "JSON namespace owner has foreign authority");
    *owner_module = (uint32_t)index + 1;
    for (uint32_t i = 0; i < count; ++i) {
        if (!source_request_poll(ctx, NULL)) return false;
        if (!(consumers[i] & flag) || i == (uint32_t)index) continue;
        status = xr_compile_module_graph_add_dependency(ctx->graph, (int)i, index);
        if (status != XR_MODULE_OK) return source_module_fail(ctx, NULL, status, "JSON namespace dependency failed");
    }
    return true;
}

static bool source_attach_json_file_owner(SourceContext *ctx, const unsigned *consumers,
    uint32_t count, unsigned flag, const char *logical, uint32_t *owner) {
    XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_STDLIB, "json", NULL};
    char *canonical = NULL;
    XrModuleStatus status = xr_compile_module_identity_from_logical(ctx->compile.resources, &authority, logical, &canonical);
    if (status != XR_MODULE_OK) return source_module_fail(ctx, NULL, status, "JSON declaration identity failed");
    bool ok = source_attach_json_owner(ctx, consumers, count, flag, -1, logical, canonical, NULL, owner);
    xr_compile_resources_free(canonical);
    return ok;
}

/* Discovery precedes relocation, so consult only the authenticated visible names.
 * Resolving a name here would create a dependency before normal semantic lookup. */
static bool source_json_history_shadow(SourceContext *ctx, uint32_t module) {
    if (!ctx->history || module != (uint32_t)ctx->graph->entry_index) return false;
    const SourceSemanticEnvironment *previous = ctx->history->unit->semantic;
    for (uint32_t i = 0; i < previous->latest_count; ++i) {
        if (!source_request_poll(ctx, NULL)) return false;
        const SourceName *binding = previous->latest[i];
        if (binding && source_text_same(ctx, NULL, binding->name, "JSON")) return true;
    }
    return false;
}

static bool source_json_discover(SourceContext *ctx) {
    if (!source_tree_open(ctx)) return false;
    uint32_t count = (uint32_t)ctx->graph->spec_count;
    unsigned *consumers = source_alloc(ctx, count, sizeof(*consumers));
    if (!consumers) return false;
    unsigned used = 0;
    bool parse_present = false, rest_present = false;
    int index = -1;
    for (uint32_t i = 0; i < count; ++i) {
        const XrModuleSpec *spec = &ctx->graph->specs[i];
        if (source_text_same(ctx, NULL, spec->canonical,
                "stdlib-module-v1:module=4:json:path=32:" XR_XIR_JSON_PARSE_DOCUMENT)) parse_present = true;
        if (source_text_same(ctx, NULL, spec->canonical,
                "stdlib-module-v1:module=4:json:path=24:" XR_XIR_JSON_REST_DOCUMENT)) rest_present = true;
        if (source_text_same(ctx, NULL, spec->canonical, xir_json_types_canonical)) {
            if (index >= 0)
                return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "JSON type owner is ambiguous");
            index = (int)i;
            if (source_owned_checked(spec)) {
                const XrXirModule *owned = source_owned_module_view(ctx, i);
                if (!owned) return false;
                uint32_t ordinal = spec->representation == XR_MODULE_CHECKED_HISTORY ?
                    spec->history_module : spec->resource->checked_module;
                XrXirStatus checked = library_json_types_validate(owned, ordinal, ctx->request);
                if (checked != XR_XIR_OK) return source_fail(ctx, NULL, checked, "invalid checked JSON type owner");
            } else if (!source_json_types_syntax(ctx, i)) {
                return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "JSON types differ from the governed source");
            }
        }
        if (ctx->diagnostic.status != XR_XIR_OK) return false;
        if (source_owned_checked(spec) || source_json_history_shadow(ctx, i)) continue;
        if (ctx->diagnostic.status != XR_XIR_OK) return false;
        if (!spec->ast_borrowed && spec->source_text && !source_text_find(ctx, spec->source_text, 'J')) {
            if (ctx->diagnostic.status != XR_XIR_OK) return false;
            continue;
        }
        ctx->module = i;
        SourcePreludeScan scan = {.ctx=ctx, .kind=SOURCE_DISCOVER_JSON};
        if (!source_scoped_type_scan(source_module_root(ctx, i), &scan)) return false;
        consumers[i] = scan.json_owners;
        used |= scan.json_owners;
    }
    if (parse_present || (used & SOURCE_JSON_PARSE)) {
        if (!source_attach_json_file_owner(ctx, consumers, count, SOURCE_JSON_PARSE,
                XR_XIR_JSON_PARSE_DOCUMENT, &ctx->json_parse_module)) return false;
        used |= SOURCE_JSON_TYPES;
        /* Source scalar readers import the dynamic document reader for
         * generic Value and Object. Older Checked packets own their closure. */
        if (!source_owned_checked(&ctx->graph->specs[ctx->json_parse_module - 1])) used |= SOURCE_JSON_DYNAMIC;
    }
    if ((used & SOURCE_JSON_DYNAMIC) && !source_attach_json_file_owner(ctx, consumers, count,
            SOURCE_JSON_DYNAMIC, "json/dynamic-document.xr", &ctx->json_dynamic_module)) return false;
    if ((used & SOURCE_JSON_ENCODE) && !source_attach_json_file_owner(ctx, consumers, count,
            SOURCE_JSON_ENCODE, "json/dynamic-encoding.xr", &ctx->json_encode_module)) return false;
    if ((used & SOURCE_JSON_REQUIRE) && !source_attach_json_file_owner(ctx, consumers, count,
            SOURCE_JSON_REQUIRE, "json/path-require.xr", &ctx->json_require_module)) return false;
    if ((used & SOURCE_JSON_EDIT) && !source_attach_json_file_owner(ctx, consumers, count,
            SOURCE_JSON_EDIT, "json/path-editing.xr", &ctx->json_edit_module)) return false;
    if ((used & SOURCE_JSON_MERGE) && !source_attach_json_file_owner(ctx, consumers, count,
            SOURCE_JSON_MERGE, "json/merge-rest.xr", &ctx->json_merge_module)) return false;
    if ((rest_present || (used & SOURCE_JSON_REST)) && !source_attach_json_file_owner(ctx, consumers, count,
            SOURCE_JSON_REST, XR_XIR_JSON_REST_DOCUMENT, &ctx->json_rest_module)) return false;
    if ((used & SOURCE_JSON_TYPES) && !source_attach_json_owner(ctx, consumers, count, SOURCE_JSON_TYPES, index,
            xir_json_types_logical, xir_json_types_canonical, xir_json_types_source, &ctx->json_types_module)) return false;
    if (ctx->json_parse_module) {
        XrModuleStatus status = xr_compile_module_graph_add_dependency(ctx->graph,
            (int)(ctx->json_parse_module - 1), (int)(ctx->json_types_module - 1));
        if (status != XR_MODULE_OK)
            return source_module_fail(ctx, NULL, status, "JSON scalar reader requires its enum declarations");
        const XrModuleSpec *parser = &ctx->graph->specs[ctx->json_parse_module - 1];
        for (int i = 0; i < parser->dep_count; ++i) {
            if (!source_request_poll(ctx, NULL)) return false;
            int dependency_index = parser->dep_indices[i];
            const XrModuleSpec *dependency = &ctx->graph->specs[dependency_index];
            if (source_owned_checked(dependency) || dependency->authority.kind != XR_MODULE_IDENTITY_STDLIB ||
                !source_text_same(ctx, NULL, dependency->authority.namespace_id, "json") ||
                !source_text_same(ctx, NULL, dependency->logical_path, "json/object-field-decoding.xr")) continue;
            /* The parser loads its dependencies after the implicit namespace scan. */
            status = xr_compile_module_graph_add_dependency(ctx->graph, dependency_index, (int)(ctx->json_types_module - 1));
            if (status != XR_MODULE_OK)
                return source_module_fail(ctx, NULL, status, "JSON record scanner requires its enum declarations");
            break;
        }
    }
    if (ctx->json_dynamic_module) {
        XrModuleStatus status = xr_compile_module_graph_add_dependency(ctx->graph,
            (int)(ctx->json_dynamic_module - 1), (int)(ctx->json_types_module - 1));
        if (status != XR_MODULE_OK)
            return source_module_fail(ctx, NULL, status, "JSON dynamic reader requires its enum declarations");
    }
    if (ctx->json_require_module) {
        XrModuleStatus status = xr_compile_module_graph_add_dependency(ctx->graph,
            (int)(ctx->json_require_module - 1), (int)(ctx->json_types_module - 1));
        if (status != XR_MODULE_OK)
            return source_module_fail(ctx, NULL, status, "JSON required reader needs its PathError declaration");
    }
    if (ctx->json_edit_module) {
        XrModuleStatus status = xr_compile_module_graph_add_dependency(ctx->graph,
            (int)(ctx->json_edit_module - 1), (int)(ctx->json_types_module - 1));
        if (status != XR_MODULE_OK)
            return source_module_fail(ctx, NULL, status, "JSON path editor needs its PathError declaration");
    }
    if (ctx->json_rest_module) {
        XrModuleStatus status = xr_compile_module_graph_add_dependency(ctx->graph,
            (int)(ctx->json_rest_module - 1), (int)(ctx->json_types_module - 1));
        if (status != XR_MODULE_OK)
            return source_module_fail(ctx, NULL, status, "JSON rest parser requires its enum declarations");
    }
    if ((used & SOURCE_JSON_SYNTAX) && !source_attach_json_file_owner(ctx, consumers, count,
            SOURCE_JSON_SYNTAX, "json/syntax.xr", &ctx->json_syntax_module)) return false;
    if ((used & SOURCE_JSON_INSPECTION) && !source_attach_json_file_owner(ctx, consumers, count,
            SOURCE_JSON_INSPECTION, "json/inspection.xr", &ctx->json_inspection_module)) return false;
    return ctx->diagnostic.status == XR_XIR_OK;
}

/* A stream answers its receives with the prelude's Recv, so produce and merge
 * need the prelude; a module that declares a top-level name of the same
 * spelling calls its own declaration instead. */
static bool source_prelude_top_level(SourceContext *ctx,SourceNode *program,const char *word) {
    if (!program || source_form(ctx, program) != AST_PROGRAM) return false;
    for (int i=0;i<source_program_form(ctx, program).count;++i) {
        SourceNode *node=source_program_form(ctx, program).statements[i];
        const char *name=!node ? NULL : source_form(ctx, node)==AST_FUNCTION_DECL ? source_function_decl_form(ctx, node).name :
            source_form(ctx, node)==AST_VAR_DECL || source_form(ctx, node)==AST_CONST_DECL ? source_var_decl_form(ctx, node).name : NULL;
        if (name && source_text_same(ctx,node,name,word)) return true;
    }
    return false;
}
static bool source_prelude_discover(SourceContext *ctx) {
    if (!source_tree_open(ctx)) return false;
    uint32_t original=(uint32_t)ctx->graph->spec_count;
    bool *needed=source_alloc(ctx,original,sizeof(*needed));
    if (original && !needed) return false;
    bool any=false;
    for (uint32_t m=0;m<original;++m) {
        ctx->module=m; SourceNode *ast=source_module_root(ctx, m);
        SourcePreludeScan scan={.ctx=ctx, .kind=SOURCE_DISCOVER_PRELUDE,
            .produce_shadowed=source_prelude_top_level(ctx,ast,"produce"),
            .merge_shadowed=source_prelude_top_level(ctx,ast,"merge")};
        if (ctx->diagnostic.status!=XR_XIR_OK || !source_prelude_scan(ast,&scan)) return false;
        needed[m]=scan.needed; any|=scan.needed;
    }
    /* Checked dependencies have no AST. An imported nominal witness can need
     * the prelude it already owns even without a named prelude type in Source. */
    int index=-1;
    for (uint32_t m=0;m<original;++m) {
        const XrModuleSpec *spec=&ctx->graph->specs[m];
        if (!source_owned_checked(spec)) continue;
        bool canonical=source_text_same(ctx,NULL,spec->canonical,XIR_PRELUDE_CANONICAL);
        if (ctx->diagnostic.status!=XR_XIR_OK) return false;
        if (!canonical) continue;
        if (index>=0)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"governed Checked prelude is not unique");
        index=(int)m;
    }
    if (!any && index<0) return true;
    XrModuleIdentityAuthority authority={XR_MODULE_IDENTITY_STDLIB,"prelude",NULL};
    XrModuleStatus status=index<0?
        xr_compile_module_graph_include_catalog_logical(ctx->graph,&authority,XIR_PRELUDE_LOGICAL,&index):XR_MODULE_OK;
    if (status!=XR_MODULE_OK) return source_module_fail(ctx,NULL,status,"canonical prelude Catalog selection failed");
    if (index<0) {
        char *error=NULL;
        status=xr_compile_module_graph_include_logical_source(ctx->graph,&authority,XIR_PRELUDE_LOGICAL,
            NULL,xir_prelude_source.text,&error);
        if (status!=XR_MODULE_OK) source_module_fail(ctx,NULL,status,error ? error : "canonical prelude Source discovery failed");
        xr_compile_resources_free(error);
        if (status!=XR_MODULE_OK) return false;
        status=xr_compile_module_graph_find(ctx->graph,XIR_PRELUDE_CANONICAL,&index);
    }
    if (status!=XR_MODULE_OK || index<0)
        return source_module_fail(ctx,NULL,status==XR_MODULE_OK ? XR_MODULE_INVALID : status,"canonical prelude identity is missing");
    const XrModuleSpec *selected=&ctx->graph->specs[index];
    if (source_owned_checked(selected)) {
        const XrXirModule *owner=source_owned_module_view(ctx,(uint32_t)index);
        if (!owner) return false;
        uint32_t ordinal=selected->representation==XR_MODULE_CHECKED_HISTORY ?
            selected->history_module : selected->resource->checked_module;
        bool admitted=false;
        XrXirStatus checked=library_prelude_module(owner,ordinal,&admitted,ctx->request);
        if (checked!=XR_XIR_OK || !admitted)
            return source_fail(ctx,NULL,checked==XR_XIR_OK?XR_XIR_BAD_STRUCTURE:checked,
                "governed Checked prelude inventory is invalid");
    }
    ctx->prelude_module=(uint32_t)index+1;
    for (uint32_t m=0;m<original;++m) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (needed[m] && m!=(uint32_t)index) {
            status=xr_compile_module_graph_add_dependency(ctx->graph,(int)m,index);
            if (status!=XR_MODULE_OK) return source_module_fail(ctx,NULL,status,"canonical prelude dependency failed");
        }
    }
    return true;
}

static SourceName *source_prelude_name(SourceContext *ctx,const char *name) {
    if (!ctx->prelude_module || !ctx->names || !name) return NULL;
    bool known=source_prelude_class_name(ctx,NULL,name) || source_text_same(ctx,NULL,name,"Stringable");
    for (uint32_t e=0;e<xir_prelude_source.enum_count && !known;++e) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return NULL;
        known=source_text_same(ctx,NULL,name,xir_prelude_source.enums[e].name);
    }
    if (!known) return NULL;
    uint32_t module=ctx->prelude_module-1;
    if (module>=ctx->module_count) return NULL;
    bool dependency=ctx->module==module;
    const XrModuleSpec *consumer=&ctx->graph->specs[ctx->module];
    for (int i=0;i<consumer->dep_count && !dependency;++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return NULL;
        dependency=consumer->dep_indices[i]==(int)module;
    }
    return dependency ? find_name(ctx,ctx->names[module],name) : NULL;
}
/* True when the type is an instance of the prelude ContextKey class. */
static bool source_context_key_type(SourceContext *ctx,XrXirType type) {
    const SourceName *key=source_prelude_name(ctx,"ContextKey");
    const XrXirTypeNode *node=xr_xir_type_node(&ctx->types,type);
    return key && key->kind==SOURCE_NOMINAL && node && node->kind==XR_XIR_TYPE_NOMINAL &&
        node->nominal.declaration==key->index;
}
static SourceName *source_prelude_lookup(SourceContext *ctx,const char *name) {
    if (source_native_type_shadowed(ctx,name)) return NULL;
    return source_prelude_name(ctx,name);
}
static bool source_prelude_bind(SourceContext *ctx,SourceName *symbol,XrXirNominalDeclaration *record) {
    if (!ctx->prelude_module || ctx->module!=ctx->prelude_module-1) return true;
    const bool owned=source_module_declares(ctx,ctx->module,symbol->node);
    if(source_text_same(ctx,symbol->node,symbol->name,"ContextKey")) {
        if (!owned || source_form(ctx, symbol->node) != AST_CLASS_DECL || record->kind != XR_XIR_NOMINAL_CLASS ||
            record->exported != 1 || source_class_decl_form(ctx, symbol->node).type_param_count != 1)
            return source_fail(ctx,symbol->node,XR_XIR_BAD_STRUCTURE,"canonical ContextKey source owner is invalid");
        return true;
    }
    if(source_text_same(ctx,symbol->node,symbol->name,"Context")) {
        if (!owned || source_form(ctx, symbol->node) != AST_CLASS_DECL || record->kind != XR_XIR_NOMINAL_CLASS ||
            record->exported != 1 || source_class_decl_form(ctx, symbol->node).type_param_count)
            return source_fail(ctx,symbol->node,XR_XIR_BAD_STRUCTURE,"canonical Context source owner is invalid");
        return true;
    }
    if(source_text_same(ctx,symbol->node,symbol->name,"Range")) {
        if(!owned || source_form(ctx, symbol->node)!=AST_CLASS_DECL || record->kind!=XR_XIR_NOMINAL_CLASS ||
            record->exported!=1 || source_class_decl_form(ctx, symbol->node).type_param_count)
            return source_fail(ctx,symbol->node,XR_XIR_BAD_STRUCTURE,"canonical Range source owner is invalid");
        return true;
    }
    const XirPreludeEnum *expected=NULL;
    for (uint32_t e=0;e<xir_prelude_source.enum_count;++e) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (source_text_same(ctx,symbol->node,symbol->name,xir_prelude_source.enums[e].name)) expected=&xir_prelude_source.enums[e];
    }
    if (!owned || !expected || source_form(ctx, symbol->node)!=AST_ENUM_DECL ||
        source_enum_decl_form(ctx, symbol->node).type_param_count!=(int)expected->parameter_count || record->kind!=XR_XIR_NOMINAL_ENUM || record->exported!=1)
        return source_fail(ctx,symbol->node,XR_XIR_BAD_STRUCTURE,"canonical prelude enum owner is invalid");
    /* CryptoError remains an ordinary owned enum with no native privileges. */
    if (!expected->native_id) return true;
    const XrNativeTypeDeclaration *native=xr_native_declaration_by_id(expected->native_id);
    if (!source_native_admit(ctx,native) || !native || native->id!=expected->native_id ||
        !source_text_same(ctx,symbol->node,symbol->name,native->name) ||
        !source_span_same(ctx,symbol->node,(const char *)native->source_fingerprint.bytes,
            (const char *)xir_prelude_source.input_sha256,sizeof(xir_prelude_source.input_sha256)))
        return source_fail(ctx,symbol->node,XR_XIR_BAD_STRUCTURE,"canonical native prelude input differs");
    record->native.native_id=native->id;
    return source_copy_bytes(ctx,symbol->node,record->native.source_fingerprint,native->source_fingerprint.bytes,
        sizeof(record->native.source_fingerprint));
}

static bool source_ordering_type(SourceContext *ctx,XrXirType *type) {
    SourceName *name=source_prelude_name(ctx,"Ordering");
    if (!name || name->kind!=SOURCE_NOMINAL)
        return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"governed Ordering type is outside this module's authority");
    *type=name->type;return true;
}
