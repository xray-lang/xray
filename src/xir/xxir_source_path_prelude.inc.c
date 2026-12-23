/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_path_prelude.inc.c - Discover the real Path owner without importing values
 *
 * KEY CONCEPT:
 *   Type spelling observes one ordinary declaration in the complete checking graph.
 */
#include "xxir_path_prelude.h"
static bool source_discovery_name(SourcePreludeScan *scan,const char *name) {
    const char *subject = scan->kind == SOURCE_DISCOVER_PATH ? "Path" : "JSON";
    return name && source_text_same(scan->ctx,NULL,name,subject);
}
static bool source_destructure_shadows(SourcePreludeScan *scan, const SourceDestructure *pattern, unsigned depth) {
    if (!pattern || !source_request_poll(scan->ctx, NULL)) return false;
    if (depth >= 128) return source_fail(scan->ctx, NULL, XR_XIR_BUDGET, "binding discovery depth exhausted");
    if (source_destructure_form(scan->ctx, pattern).type == PATTERN_IDENTIFIER) return source_discovery_name(scan, source_destructure_form(scan->ctx, pattern).as.identifier.name);
    if (source_destructure_form(scan->ctx, pattern).type != PATTERN_TUPLE && source_destructure_form(scan->ctx, pattern).type != PATTERN_ARRAY) return false;
    if (source_destructure_form(scan->ctx, pattern).as.array.element_count < 0 || (source_destructure_form(scan->ctx, pattern).as.array.element_count && !source_destructure_form(scan->ctx, pattern).as.array.elements))
        return source_fail(scan->ctx, NULL, XR_XIR_BAD_STRUCTURE, "binding discovery fields are missing");
    for (int i = 0; i < source_destructure_form(scan->ctx, pattern).as.array.element_count; ++i) {
        if (source_destructure_shadows(scan, source_destructure_form(scan->ctx, pattern).as.array.elements[i], depth + 1)) return true;
        if (scan->ctx->diagnostic.status != XR_XIR_OK) break;
    }
    return false;
}
static bool source_discovery_shadow(SourcePreludeScan *scan,SourceNode *node) {
    SourceContext *ctx=scan->ctx;
    const char *name=source_form(scan->ctx, node)==AST_CLASS_DECL?source_class_decl_form(scan->ctx, node).name:
        source_form(scan->ctx, node)==AST_STRUCT_DECL?source_class_decl_form(scan->ctx, node).name:
        source_form(scan->ctx, node)==AST_ENUM_DECL?source_enum_decl_form(scan->ctx, node).name:
        source_form(scan->ctx, node)==AST_FUNCTION_DECL?source_function_decl_form(scan->ctx, node).name:
        source_form(scan->ctx, node)==AST_TYPE_ALIAS?source_type_alias_form(scan->ctx, node).name:
        source_form(scan->ctx, node)==AST_VAR_DECL||source_form(scan->ctx, node)==AST_CONST_DECL?source_var_decl_form(scan->ctx, node).name:NULL;
    if(source_discovery_name(scan,name))return true;
    if (scan->kind == SOURCE_DISCOVER_JSON && source_form(scan->ctx, node) == AST_DESTRUCTURE_DECL)
        return source_destructure_shadows(scan, source_destructure_decl_form(scan->ctx, node).pattern, 0);
    if(source_form(scan->ctx, node)==AST_IMPORT_STMT) {
        SourceImportStmtForm import = source_import_stmt_form(scan->ctx, node);
        if(!import.member_count)return source_discovery_name(scan,import.alias);
        for(int i=0;i<import.member_count;++i) {
            if(!source_request_poll(ctx,node))return true;
            if(source_discovery_name(scan,import.members[i].alias?import.members[i].alias:import.members[i].name))return true;
        }
    }
    return false;
}
static bool source_pattern_binding(const SourceContext *ctx, SourceNode *node);
static bool source_match_shadows(SourcePreludeScan *scan, SourceNode *pattern, unsigned depth) {
    if (!pattern || !source_request_poll(scan->ctx, pattern)) return false;
    if (depth >= 128) return source_fail(scan->ctx, pattern, XR_XIR_BUDGET, "pattern discovery depth exhausted");
    if (source_pattern_binding(scan->ctx, pattern)) return source_discovery_name(scan, source_variable_form(scan->ctx, source_pattern_literal_form(scan->ctx, pattern).value).name);
    SourceNode **fields = NULL;
    int count = 0;
    switch (source_form(scan->ctx, pattern)) {
    case AST_PATTERN_TYPE: return source_discovery_name(scan, source_pattern_type_form(scan->ctx, pattern).binding_name);
    case AST_PATTERN_MULTI:
        if (source_pattern_multi_form(scan->ctx, pattern).count <= 0 || !source_pattern_multi_form(scan->ctx, pattern).patterns)
            return source_fail(scan->ctx, pattern, XR_XIR_BAD_STRUCTURE, "multi-pattern discovery fields are missing");
        return source_match_shadows(scan, source_pattern_multi_form(scan->ctx, pattern).patterns[0], depth + 1);
    case AST_PATTERN_ARRAY:
        if (source_discovery_name(scan, source_pattern_array_form(scan->ctx, pattern).rest_name)) return true;
        fields = source_pattern_array_form(scan->ctx, pattern).patterns; count = source_pattern_array_form(scan->ctx, pattern).count; break;
    case AST_PATTERN_TUPLE: fields = source_pattern_tuple_form(scan->ctx, pattern).patterns; count = source_pattern_tuple_form(scan->ctx, pattern).count; break;
    case AST_PATTERN_ADT: fields = source_pattern_adt_form(scan->ctx, pattern).patterns; count = source_pattern_adt_form(scan->ctx, pattern).count; break;
    default: return false;
    }
    if (count < 0 || (count && !fields))
        return source_fail(scan->ctx, pattern, XR_XIR_BAD_STRUCTURE, "pattern discovery fields are missing");
    for (int i = 0; i < count; ++i) {
        if (source_match_shadows(scan, fields[i], depth + 1)) return true;
        if (scan->ctx->diagnostic.status != XR_XIR_OK) break;
    }
    return false;
}
static bool source_scan_without(SourcePreludeScan *scan, SourceNode *node, const SourceNode *hidden) {
    const SourceNode *outer = scan->hidden;
    scan->hidden = hidden;
    bool ok = source_each_child(scan->ctx, node, source_scoped_type_scan, scan);
    scan->hidden = outer;
    return scan->ctx->diagnostic.status == XR_XIR_OK && ok;
}
/* Keep type annotations, initializers and default producers in their outer scope.
 * Only omit children where the source binding is already in scope. */
static bool source_json_scoped_children(SourcePreludeScan *scan, SourceNode *node) {
    switch (source_form(scan->ctx, node)) {
    case AST_FUNCTION_DECL: case AST_FUNCTION_EXPR: case AST_METHOD_DECL: {
        bool method = source_form(scan->ctx, node) == AST_METHOD_DECL;
        SourceParameter **params = method ? source_method_decl_form(scan->ctx, node).params : source_function_decl_form(scan->ctx, node).params;
        int count = method ? source_method_decl_form(scan->ctx, node).param_count : source_function_decl_form(scan->ctx, node).param_count;
        for (int i = 0; i < count; ++i) {
            if (!source_request_poll(scan->ctx, node)) return false;
            if (!source_discovery_name(scan, source_parameter_form(scan->ctx, params[i]).name) && !source_destructure_shadows(scan, source_parameter_form(scan->ctx, params[i]).pattern, 0)) continue;
            if (!method) return source_scan_without(scan, node, source_function_decl_form(scan->ctx, node).body);
            /* The arguments of a base call see the parameters as well. */
            const SourceMethodDeclForm declared = source_method_decl_form(scan->ctx, node);
            SourceNode *const *outer = scan->hidden_arguments;
            const int outer_count = scan->hidden_argument_count;
            scan->hidden_arguments = declared.base_args;
            scan->hidden_argument_count = declared.base_arg_count;
            const bool ok = source_scan_without(scan, node, declared.body);
            scan->hidden_arguments = outer;
            scan->hidden_argument_count = outer_count;
            return ok;
        }
        break;
    }
    case AST_FOR_IN_STMT: {
        SourceForInStmtForm loop = source_for_in_stmt_form(scan->ctx, node);
        if (source_discovery_name(scan, loop.item_name) || (loop.is_keyvalue && source_discovery_name(scan, loop.value_name))) {
            return source_scan_without(scan, node, loop.body);
        }
        break;
    }
    case AST_FOR_STMT: {
        SourceNode *initializer = source_for_stmt_form(scan->ctx, node).initializer;
        if (initializer && source_discovery_shadow(scan, initializer)) return source_scoped_type_scan(initializer, scan);
        break;
    }
    case AST_SELECT_CASE:
        if (source_select_case_form(scan->ctx, node).kind == XR_SELECT_RECV && source_discovery_name(scan, source_select_case_form(scan->ctx, node).var_name)) {
            return source_scan_without(scan, node, source_select_case_form(scan->ctx, node).body);
        }
        break;
    case AST_MATCH_ARM:
        if (source_match_shadows(scan, source_match_arm_form(scan->ctx, node).pattern, 0)) return source_scoped_type_scan(source_match_arm_form(scan->ctx, node).pattern, scan);
        break;
    case AST_TRY_CATCH: {
        SourceTryCatchForm attempt = source_try_catch_form(scan->ctx, node);
        if (!source_scoped_type_scan(attempt.try_body, scan)) return false;
        for (int i = 0; i < attempt.catch_count && !scan->needed; ++i) {
            if (!source_request_poll(scan->ctx, node)) return false;
            const SourceCatchClauseForm clause = source_catch_clause_form(scan->ctx, attempt.catch_clauses[i]);
            const bool shadowed = source_discovery_name(scan, clause.var_name) || source_match_shadows(scan, clause.pattern, 0);
            if (!source_scoped_type_scan(clause.pattern, scan) || (!shadowed && !source_scoped_type_scan(clause.body, scan))) return false;
        }
        return scan->ctx->diagnostic.status == XR_XIR_OK;
    }
    default: break;
    }
    return scan->ctx->diagnostic.status == XR_XIR_OK && source_each_child(scan->ctx, node, source_scoped_type_scan, scan);
}
static bool source_scoped_type_scan(SourceNode *node,void *pointer) {
    SourcePreludeScan *scan=pointer;if(!node||scan->needed||node==scan->hidden)return true;
    for(int i=0;i<scan->hidden_argument_count;++i)if(scan->hidden_arguments[i]==node)return true;
    if(!source_request_poll(scan->ctx,node))return false;
    if(scan->depth==128)return source_fail(scan->ctx,node,XR_XIR_BUDGET,"namespace or type discovery depth exhausted");
    SourceGenericParameter **parameters=NULL;int count=0;
    if(source_form(scan->ctx, node)==AST_FUNCTION_DECL||source_form(scan->ctx, node)==AST_FUNCTION_EXPR) {
        parameters=source_function_decl_form(scan->ctx, node).type_params;count=source_function_decl_form(scan->ctx, node).type_param_count;
    } else if(source_form(scan->ctx, node)==AST_CLASS_DECL||source_form(scan->ctx, node)==AST_STRUCT_DECL) {
        parameters=source_class_decl_form(scan->ctx, node).type_params;count=source_class_decl_form(scan->ctx, node).type_param_count;
    } else if(source_form(scan->ctx, node)==AST_METHOD_DECL) {
        parameters=source_method_decl_form(scan->ctx, node).type_params;count=source_method_decl_form(scan->ctx, node).type_param_count;
    }
    if(count<0||(count&&!parameters))return source_fail(scan->ctx,node,XR_XIR_BAD_TYPE,"namespace or type scope is malformed");
    for(int i=0;i<count;++i)
        if(parameters[i]&&source_discovery_name(scan,source_generic_parameter_form(scan->ctx, parameters[i]).name))return true;
    if(source_form(scan->ctx, node)==AST_PROGRAM) {
        for(int i=0;i<source_program_form(scan->ctx, node).count;++i)
            if(source_discovery_shadow(scan,source_program_form(scan->ctx, node).statements[i]))return scan->ctx->diagnostic.status==XR_XIR_OK;
    }
    if(source_form(scan->ctx, node)==AST_BLOCK) {
        ++scan->depth;bool valid=true;
        for(int i=0;i<source_block_form(scan->ctx, node).count&&!scan->needed;++i) {
            SourceNode *item=source_block_form(scan->ctx, node).statements[i];
            if(!source_scoped_type_scan(item,scan)){valid=false;break;}
            if(source_discovery_shadow(scan,item))break;
        }
        --scan->depth;return valid&&scan->ctx->diagnostic.status==XR_XIR_OK;
    }
    if (scan->kind == SOURCE_DISCOVER_JSON && source_form(scan->ctx, node) == AST_MEMBER_ACCESS) {
        SourceMemberAccessForm member = source_member_access_form(scan->ctx, node);
        if (member.object && source_form(scan->ctx, member.object) == AST_VARIABLE &&
            source_text_same(scan->ctx, node, source_variable_form(scan->ctx, member.object).name, "JSON")) {
            if (source_json_nominal_name(scan->ctx, member.name)) scan->json_owners |= SOURCE_JSON_TYPES;
            if (source_text_same(scan->ctx, node, member.name, "isValid")) scan->json_owners |= SOURCE_JSON_SYNTAX;
            if (source_text_same(scan->ctx, node, member.name, "parse")) scan->json_owners |= SOURCE_JSON_PARSE | SOURCE_JSON_TYPES;
            if (source_text_same(scan->ctx, node, member.name, "decode") ||
                source_text_same(scan->ctx, node, member.name, "decodeObject")) {
                scan->json_owners |= SOURCE_JSON_TYPES;
                if (scan->json_decodable_scope) scan->json_owners |= SOURCE_JSON_PARSE;
            }
            if (source_json_dynamic_declaration(scan->ctx, member.name) ||
                source_text_same(scan->ctx, node, member.name, "containsPath"))
                scan->json_owners |= SOURCE_JSON_DYNAMIC | SOURCE_JSON_TYPES;
            if (source_text_same(scan->ctx, node, member.name, "get")) {
                scan->json_owners |= SOURCE_JSON_DYNAMIC | SOURCE_JSON_TYPES;
                if (scan->json_decodable_scope) scan->json_owners |= SOURCE_JSON_PARSE;
            }
            if (source_text_same(scan->ctx, node, member.name, "require")) {
                scan->json_owners |= SOURCE_JSON_REQUIRE | SOURCE_JSON_DYNAMIC | SOURCE_JSON_TYPES;
                if (scan->json_decodable_scope) scan->json_owners |= SOURCE_JSON_PARSE;
            }
            if (source_text_same(scan->ctx, node, member.name, "set") ||
                source_text_same(scan->ctx, node, member.name, "remove"))
                scan->json_owners |= SOURCE_JSON_EDIT | SOURCE_JSON_TYPES;
            if (source_text_same(scan->ctx, node, member.name, "parseWithRest"))
                scan->json_owners |= SOURCE_JSON_REST | SOURCE_JSON_PARSE | SOURCE_JSON_DYNAMIC | SOURCE_JSON_TYPES;
            if (source_text_same(scan->ctx, node, member.name, "merge"))
                scan->json_owners |= SOURCE_JSON_MERGE | SOURCE_JSON_TYPES;
            if (source_text_same(scan->ctx, node, member.name, "stringify"))
                scan->json_owners |= SOURCE_JSON_ENCODE | SOURCE_JSON_TYPES;
            if (source_json_inspector(scan->ctx, member.name)) scan->json_owners |= SOURCE_JSON_INSPECTION;
            scan->needed = scan->json_owners == SOURCE_JSON_OWNERS;
        }
    }
    const bool decodable = scan->json_decodable_scope;
    if(!source_prelude_signature(scan,node))return false;
    if (scan->needed) return true;
    ++scan->depth;
    bool valid = scan->kind == SOURCE_DISCOVER_JSON ? source_json_scoped_children(scan, node) :
        source_each_child(scan->ctx, node, source_scoped_type_scan, scan);
    scan->json_decodable_scope = decodable;
    --scan->depth;
    return valid||source_fail(scan->ctx,node,XR_XIR_BAD_STRUCTURE,"namespace or type discovery syntax is unknown");
}
static bool source_path_owner(SourceContext *ctx,uint32_t module,const char *logical) {
    const XrModuleSpec *spec=ctx->graph->specs+module;
    if(spec->authority.kind!=XR_MODULE_IDENTITY_STDLIB||!spec->authority.namespace_id||
        !source_text_same(ctx,NULL,spec->authority.namespace_id,xir_path_prelude_module())||
        !source_text_same(ctx,NULL,spec->logical_path,logical))
        return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"Path declaration has a foreign module owner");
    if(source_owned_checked(spec))return true;
    if(!spec->source_text||!spec->ast||source_form(ctx, source_module_root(ctx, module))!=AST_PROGRAM)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"Path declaration has no complete source owner");
    XrFingerprint fingerprint;xr_module_source_fingerprint(spec->source_text,&fingerprint);
    return source_span_same(ctx,NULL,&fingerprint,&spec->source_content_fingerprint,sizeof(fingerprint))||
        source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"Path declaration source changed during discovery");
}
static bool source_path_discover(SourceContext *ctx) {
    bool needed=false;uint32_t saved=ctx->module;
    for(uint32_t m=0;m<(uint32_t)ctx->graph->spec_count&&!needed;++m) {
        if(source_owned_checked(ctx->graph->specs+m))continue;
        ctx->module=m;SourcePreludeScan scan={.ctx=ctx, .kind=SOURCE_DISCOVER_PATH};
        if(!source_scoped_type_scan(source_module_root(ctx, m),&scan)) {
            return false;
        }
        needed=scan.needed;
    }
    ctx->module=saved;if(!needed)return ctx->diagnostic.status==XR_XIR_OK;
    char logical[64],canonical[160];if(!xir_path_prelude_coordinates(logical,canonical))
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"Path builtin declaration route is missing");
    int index=-1;XrModuleStatus status=xr_compile_module_graph_find(ctx->graph,canonical,&index);
    if(status!=XR_MODULE_OK)return source_module_fail(ctx,NULL,status,"Path declaration graph lookup failed");
    if(index<0) {
        XrModuleIdentityAuthority authority={XR_MODULE_IDENTITY_STDLIB,xir_path_prelude_module(),NULL};
        status=xr_compile_module_graph_include_catalog_logical(ctx->graph,&authority,logical,&index);
        if(status!=XR_MODULE_OK)return source_module_fail(ctx,NULL,status,"Path Catalog selection failed");
    }
    if(index<0) {
        XrModuleId id={0};char *error=NULL;const XrModuleSpec *entry=ctx->graph->specs+ctx->graph->entry_index;
        status=xr_compile_module_resolver_resolve(ctx->graph->resolver,xir_path_prelude_module(),
            entry->source_path,&entry->authority,&id,&error);
        if(status==XR_MODULE_OK)status=id.source_path?
            xr_compile_module_graph_include(ctx->graph,id.source_path,&id.authority,&error):XR_MODULE_NOT_FOUND;
        if(status!=XR_MODULE_OK)source_module_fail(ctx,NULL,status,error?error:"Path declaration source discovery failed");
        xr_compile_resources_free(error);xr_compile_module_id_cleanup(&id);if(status!=XR_MODULE_OK)return false;
        status=xr_compile_module_graph_find(ctx->graph,canonical,&index);
    }
    return status==XR_MODULE_OK&&index>=0?source_path_owner(ctx,(uint32_t)index,logical):
        source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"Path declaration module is missing");
}
static bool source_path_prelude_type(SourceContext *ctx,XrXirType *type) {
    char logical[64],canonical[160];if(!xir_path_prelude_coordinates(logical,canonical))return false;
    int module=-1;XrModuleStatus status=xr_compile_module_graph_find(ctx->graph,canonical,&module);
    if(status!=XR_MODULE_OK||module<0||!source_path_owner(ctx,(uint32_t)module,logical))
        return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"Path type has no complete declaring module");
    SourceName *symbol=find_name(ctx,ctx->names[module],"Path");
    XrXirNominalTable table={ctx->nominals.declarations,ctx->nominals.count,NULL};
    XrXirDeclarations declarations={.modules=ctx->modules,.module_count=ctx->module_count};
    if(!symbol||symbol->kind!=SOURCE_NOMINAL||!xir_path_prelude_type(&declarations,&table,symbol->index))
        return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"Path type has no unique exported ordinary class");
    *type=symbol->type;return true;
}
