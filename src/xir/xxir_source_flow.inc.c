/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_flow.inc.c - What the program tree knows of each read, and where a borrowed local lives
 *
 * KEY CONCEPT:
 *   A narrowed name keeps the storage of its declared type. The tree gives every
 *   read the type its checks proved, so a read unwraps the storage that far.
 */
/* This many optional layers of the declared type hold a value, and when `member`
 * is not Unit the value under them is that one member of its union. */
typedef struct SourceNarrowing { uint32_t layers; XrXirType member; } SourceNarrowing;
#define SOURCE_STRING_INDEX "E0322: a string takes no index and no range: use slice() for a part of it, or runes() to go through it"
static bool source_null_syntax(const SourceNode *node);
static bool source_tree_type(SourceContext *ctx, XrHirTypeId id, uint32_t depth, XrXirType *output);
static bool source_unwrap_value(SourceContext *ctx, SourceNode *node, SourceValue nullable, SourceValue *value);
static bool source_narrow_value(SourceContext *ctx, SourceNode *node, SourceNarrowing known, SourceValue *value);
/* `place` is a read of `name` or a path that starts at one. */
static SourceNarrowing source_narrowing(SourceContext *ctx, const SourceNode *place, const SourceName *name) {
    SourceNarrowing known = {0, XR_XIR_UNIT};
    if (!name || (name->kind != SOURCE_LOCAL && name->kind != SOURCE_SLOT)) return known;
    while (place && (source_is_member(ctx, place) || source_is_index(ctx, place) || source_opens_nullable(place)))
        place = source_child(ctx, place, 0);
    if (!place || source_made(place) || !source_is(place, XR_HIR_NODE_REFERENCE) || !place->row.type) return known;
    const XrHirTreeView *view = &ctx->tree->view;
    XrHirDefId definition = place->row.data;
    while (view->definitions[definition - 1].target) definition = view->definitions[definition - 1].target;
    XrHirTypeId declared = view->definitions[definition - 1].value;
    while (declared && declared != place->row.type) {
        const XrXirTypeNode *type = xr_xir_type_node(view->pool, xr_hir_type_of(declared));
        if (!type || type->kind != XR_XIR_TYPE_NULLABLE) {
            if (!source_tree_type(ctx, place->row.type, 0, &known.member)) known.member = XR_XIR_UNIT;
            break;
        }
        ++known.layers;
        declared = xr_hir_type_id(type->element);
    }
    return known;
}
static XrXirType source_narrowed_type(SourceContext *ctx, const SourceName *name, SourceNarrowing known) {
    XrXirType type = name ? name->type : XR_XIR_UNIT;
    for (uint32_t layer = 0; layer < known.layers; ++layer) {
        if (!xr_xir_type_is_nullable(&ctx->types, type)) {
            source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "a read is narrowed past the optional layers of its name");
            return XR_XIR_UNIT;
        }
        type = xr_xir_nullable_element(&ctx->types, type);
    }
    if (!known.member) return type;
    if (!xr_xir_data_union_contains(&ctx->types, type, known.member)) {
        source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "a read is narrowed to no member of its name's union");
        return XR_XIR_UNIT;
    }
    return known.member;
}
static XrXirType source_read_type(SourceContext *ctx, const SourceNode *place, const SourceName *name) {
    return source_narrowed_type(ctx, name, source_narrowing(ctx, place, name));
}
/* The layers of a read that checks already opened and that no `!` or `??` around
 * the read has used yet. Such an operator then has nothing left to open. */
typedef struct SourceClaims { const SourceName *name; uint32_t left, used; } SourceClaims;
static SourceClaims source_claims(SourceContext *ctx, const SourceNode *node) {
    uint32_t used = 0;
    for (; node && (source_is(node, XR_HIR_NODE_OPTIONAL_FORCE) || source_is(node, XR_HIR_NODE_OPTIONAL_ELSE));
        node = source_child(ctx, node, 0)) ++used;
    if (!node || !source_is_name(node)) return (SourceClaims){0};
    const SourceName *name = visible_name(ctx, source_variable_form(ctx, node).name);
    const uint32_t layers = source_narrowing(ctx, node, name).layers;
    return (SourceClaims){name, layers > used ? layers - used : 0, used};
}
/* Looks for a write, a ref or a capture of one name in a whole region, dead branches included. */
typedef struct SourceWriteScan {
    SourceContext *ctx;
    const char *name;
    uint32_t depth;
    bool inside_closure, found;
    bool script; /* the region is a module, whose declarations do not see the locals of its statements */
    SourceNode *hidden_body;
} SourceWriteScan;
/* Pattern targets are not expression children in the AST walker. Unknown
 * assignment shapes conservatively prevent direct storage. */
static bool source_tuple_assignment_writes(SourceWriteScan *scan,SourceNode *node,bool *writes) {
    const SourceDestructure *pattern=source_destructure_assign_form(scan->ctx, node).pattern;*writes=true;
    if (!pattern || !source_takes_tuple(pattern) || source_destructure_form(scan->ctx, pattern).as.array.element_count<0 ||
        (source_destructure_form(scan->ctx, pattern).as.array.element_count && !source_destructure_form(scan->ctx, pattern).as.array.elements)) return true;
    for (int i=0;i<source_destructure_form(scan->ctx, pattern).as.array.element_count;++i) {
        if (!source_request_poll(scan->ctx,node)) return false;
        const SourceDestructure *field=source_destructure_form(scan->ctx, pattern).as.array.elements[i];
        if (!field || (!source_takes_nothing(field) && !source_takes_name(field))) return true;
        if (source_takes_name(field) && (!source_destructure_form(scan->ctx, field).as.identifier.name ||
            source_text_same(scan->ctx,node,source_destructure_form(scan->ctx, field).as.identifier.name,scan->name))) return true;
    }
    *writes=false;return true;
}
static bool source_write_scan(SourceNode *node, void *pointer) {
    SourceWriteScan *scan = pointer;
    if (!node || scan->found) return true;
    if (!((scan->ctx)->diagnostic.status == XR_XIR_OK)) return false;
    if (!source_request_poll(scan->ctx,node)) return false;
    if(node==scan->hidden_body)return true;
    if (scan->script && scan->depth==1 && source_item(scan->ctx,node)!=XR_HIR_DEF_NONE) return true;
    if (scan->depth == 128) return source_fail(scan->ctx, node, XR_XIR_BUDGET, "write scan depth exhausted");
    if (scan->inside_closure && source_is_name(node) &&
        source_text_same(scan->ctx,node,source_variable_form(scan->ctx, node).name,scan->name)) {scan->found=true;return true;}
    const char *written = NULL;
    switch (source_kind(node)) {
    case XR_HIR_NODE_ASSIGN:
        if (source_is_name_assignment(scan->ctx, node)) written = source_assignment_form(scan->ctx, node).name;
        break;
    case XR_HIR_NODE_DESTRUCTURE: {
        if (source_is_destructure_binding(node)) break;
        bool writes=false;
        if (!source_tuple_assignment_writes(scan,node,&writes)) return false;
        if (writes) {scan->found=true;return true;}
        break;
    }
    case XR_HIR_NODE_UPDATE: written = source_written_update(scan->ctx, node); break;
    case XR_HIR_NODE_BIND: {
        const SourceVarDeclForm declared = source_var_decl_form(scan->ctx, node);
        SourceNode *root = declared.borrows ? source_ref_root_syntax(scan->ctx, declared.initializer) : NULL;
        if (root && source_is_name(root)) written = source_variable_form(scan->ctx, root).name;
        break;
    }
    case XR_HIR_NODE_CALL: {
        const SourceCallExprForm call = source_call_expr_form(scan->ctx, node);
        for (int a = 0; a < call.arg_count; ++a) {
            if (!call.arg_accesses || !xr_call_arg_access_lends(call.arg_accesses[a])) continue;
            SourceNode *root=source_ref_root_syntax(scan->ctx,call.arguments[a]);
            if (scan->ctx->diagnostic.status!=XR_XIR_OK) return false;
            if (!root || !source_is_name(root) ||
                source_text_same(scan->ctx,node,source_variable_form(scan->ctx, root).name,scan->name)) {scan->found=true;return true;}
        }
        break;
    }
    default: break;
    }
    if (written && source_text_same(scan->ctx,node,written,scan->name)) {scan->found=true;return true;}
    bool inside = scan->inside_closure;SourceNode *hidden=scan->hidden_body;
    if(source_is(node, XR_HIR_NODE_CLOSURE) || source_item(scan->ctx, node) == XR_HIR_DEF_FUNCTION) {
        SourceFunctionDeclForm function = source_function_decl_form(scan->ctx, node);
        if(function.param_count<0 || (function.param_count&&!function.params))
            return source_fail(scan->ctx,node,XR_XIR_BAD_STRUCTURE,"write scan has no actual parameter bindings");
        for(int p=0;p<function.param_count;++p) {
            if(!source_request_poll(scan->ctx,node))return false;
            const SourceParameter *parameter=function.params[p];
            if(parameter && !source_parameter_form(scan->ctx, parameter).pattern && source_parameter_form(scan->ctx, parameter).name &&
                source_text_same(scan->ctx,node,source_parameter_form(scan->ctx, parameter).name,scan->name))scan->hidden_body=function.body;
        }
    }
    if (source_is(node, XR_HIR_NODE_CLOSURE) || source_item(scan->ctx, node) == XR_HIR_DEF_FUNCTION || source_is(node, XR_HIR_NODE_DEFER) ||
        source_is_method(scan->ctx, node)) scan->inside_closure = true;
    ++scan->depth;
    bool ok = source_each_child(scan->ctx, node, source_write_scan, scan);
    --scan->depth; scan->inside_closure = inside;scan->hidden_body=hidden;
    return ok || source_fail(scan->ctx, node, XR_XIR_BAD_STRUCTURE, "unknown syntax in write scan");
}
/* This is a physical storage choice for an actual mutable local, not a
 * language or callee promise. Possible writes/ref/captures conservatively
 * prevent it, including unreachable syntax. A function's actual parameters
 * shadow the binding in its body; default expressions are still visited. Ordinary Cell,
 * module storage and all borrowed lifetime checks retain their old authority. */
static bool source_local_borrowed_storage(SourceContext *ctx,const SourceName *symbol,bool *direct) {
    *direct=false;
    if (!symbol || symbol->kind!=SOURCE_LOCAL || !symbol->mutable || symbol->construction ||
        !symbol->node || !source_is_variable(ctx, symbol->node)) return true;
    const XrXirTypeNode *shape=xr_xir_type_node(&ctx->types,symbol->type);
    if (!shape || (shape->kind!=XR_XIR_TYPE_SLICE && shape->kind!=XR_XIR_TYPE_MUT_SLICE &&
        shape->kind!=XR_XIR_TYPE_TUPLE && shape->kind!=XR_XIR_TYPE_NULLABLE &&
        shape->kind!=XR_XIR_TYPE_PTR && shape->kind!=XR_XIR_TYPE_MUT_PTR && shape->kind!=XR_XIR_TYPE_CALLABLE)) return true;
    uint32_t flags=0;
    XrXirStatus status=xr_xir_compile_view_type_flags(&ctx->compile,&ctx->types,symbol->type,&flags);
    if (status!=XR_XIR_OK) return source_fail(ctx,symbol->node,status,"local borrowed storage type flags failed");
    if (!flags && shape->kind!=XR_XIR_TYPE_CALLABLE && !xr_xir_type_is_pointer(&ctx->types,symbol->type)) return true;
    const SourceFunction *body=&ctx->bodies[ctx->function];SourceNode *region=NULL;
    if (ctx->function<(uint32_t)ctx->graph->spec_count && ctx->function==ctx->module) {
        SourceNode *ast=source_module_root(ctx, ctx->module);
        if (ast && source_is(ast, XR_HIR_NODE_MODULE)) region=ast;
    } else if (body->node) {
        const SourceNode *owner=source_is(body->node, XR_HIR_NODE_CLOSURE) ? source_only(ctx, body->node) : body->node;
        if (source_is(owner, XR_HIR_NODE_FUNCTION) || source_is(owner, XR_HIR_NODE_DEFER)) region=source_only(ctx, owner);
    }
    if (!region) return true; /* An incomplete or opaque region grants nothing. */
    SourceWriteScan scan={.ctx=ctx,.name=symbol->name,.script=source_is(region,XR_HIR_NODE_MODULE)};
    if (!source_write_scan(region,&scan)) return false;
    *direct=!scan.found;return true;
}
