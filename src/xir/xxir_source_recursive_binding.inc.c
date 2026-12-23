/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_recursive_binding.inc.c - Read-only local initializer self references
 *
 * KEY CONCEPT:
 *   A fixed local callable can rebuild itself from its real captures. Reassigned
 *   or borrowed bindings retain their ordinary shared-Cell admission boundary.
 */
typedef struct SourceRecursiveBindingScan {
    SourceContext *ctx;
    SourceNode *binding;
    const char *name;
    uint32_t depth;
    bool readonly, referenced;
} SourceRecursiveBindingScan;
static bool source_recursive_binding_scan(SourceNode *node,void *opaque) {
    SourceRecursiveBindingScan *scan=opaque;
    if(!node || !scan->readonly)return true;
    if(scan->depth>=128){scan->readonly=false;return true;}
    const char *written=NULL;
    switch(source_kind(node)) {
    case XR_HIR_NODE_NAME:case XR_HIR_NODE_REFERENCE:case XR_HIR_NODE_FIELD:
        if(source_is_member(scan->ctx, node)) {
            const SourceNode *object=source_only(scan->ctx, node);
            if(object && source_is_name(object))written=source_written_name(scan->ctx, object);
        } else if(source_is_name(node) && source_text_same(scan->ctx,node,source_variable_form(scan->ctx, node).name,scan->name))scan->referenced=true;
        break;
    case XR_HIR_NODE_ASSIGN:
        if(source_is_name_assignment(scan->ctx, node))written=source_assignment_form(scan->ctx, node).name;
        break;
    case XR_HIR_NODE_UPDATE:written=source_written_update(scan->ctx, node);break;
    case XR_HIR_NODE_BIND:
        if(node!=scan->binding)written=source_var_decl_form(scan->ctx, node).name;
        break;
    case XR_HIR_NODE_DESTRUCTURE:case XR_HIR_NODE_MOVE:case XR_HIR_NODE_UNSAFE:case XR_HIR_NODE_MATCH:
    case XR_HIR_NODE_HANDLE:case XR_HIR_NODE_FOR_IN:
        scan->readonly=false;return true;
    case XR_HIR_NODE_FUNCTION:case XR_HIR_NODE_CLOSURE: {
        if(source_is_member_function(scan->ctx, node))break;
        SourceFunctionDeclForm decl = source_function_decl_form(scan->ctx, node);
        if(source_item(scan->ctx, node) == XR_HIR_DEF_FUNCTION)written=decl.name;
        for(int i=0;i<decl.param_count;++i)
            if(source_text_same(scan->ctx,node,source_parameter_form(scan->ctx, decl.params[i]).name,scan->name))scan->readonly=false;
        break;
    }
    case XR_HIR_NODE_CALL:case XR_HIR_NODE_OPTIONAL_SCOPE:
        if(!source_is_call(scan->ctx, node))break;
        for(int i=0;i<source_call_expr_form(scan->ctx, node).arg_count;++i)
            if(source_call_expr_form(scan->ctx, node).arg_accesses && source_call_expr_form(scan->ctx, node).arg_accesses[i]!=XR_CALL_ARG_PLAIN)
                scan->readonly=false;
        break;
    default:break;
    }
    if(written && source_text_same(scan->ctx,node,written,scan->name))scan->readonly=false;
    if(scan->ctx->diagnostic.status!=XR_XIR_OK)return false;
    ++scan->depth;bool known=source_each_child(scan->ctx, node,source_recursive_binding_scan,scan);--scan->depth;
    if(!known)scan->readonly=false;
    return scan->ctx->diagnostic.status==XR_XIR_OK;
}
static bool source_recursive_binding_readonly(SourceContext *ctx,SourceNode *binding) {
    SourceNode *initial=source_var_decl_form(ctx, binding).initializer,*owner=ctx->bodies[ctx->function].node;
    if(!initial || !source_is(initial, XR_HIR_NODE_CLOSURE) || !source_function_decl_form(ctx, initial).return_type ||
        !owner || (!source_is(owner, XR_HIR_NODE_CLOSURE) && source_item(ctx, owner) != XR_HIR_DEF_FUNCTION) ||
        visible_name(ctx,source_var_decl_form(ctx, binding).name))return false;
    SourceRecursiveBindingScan scan={ctx,binding,source_var_decl_form(ctx, binding).name,0,true,false};
    if(!source_recursive_binding_scan(initial,&scan) || !scan.readonly || !scan.referenced)return false;
    return source_recursive_binding_scan(owner,&scan) && scan.readonly;
}
