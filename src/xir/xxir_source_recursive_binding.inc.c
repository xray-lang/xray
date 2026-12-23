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
    switch(source_form(scan->ctx, node)) {
    case AST_VARIABLE:
        if(source_text_same(scan->ctx,node,source_variable_form(scan->ctx, node).name,scan->name))scan->referenced=true;
        break;
    case AST_ASSIGNMENT:written=source_assignment_form(scan->ctx, node).name;break;
    case AST_COMPOUND_ASSIGNMENT:written=source_compound_assignment_form(scan->ctx, node).name;break;
    case AST_INC:written=source_inc_form(scan->ctx, node).name;break;
    case AST_DEC:written=source_inc_form(scan->ctx, node).name;break;
    case AST_VAR_DECL:case AST_CONST_DECL:
        if(node!=scan->binding)written=source_var_decl_form(scan->ctx, node).name;
        break;
    case AST_DESTRUCTURE_ASSIGN:case AST_DESTRUCTURE_DECL:
    case AST_MOVE_EXPR:case AST_UNSAFE_EXPR:case AST_MATCH_EXPR:
    case AST_TRY_CATCH:case AST_FOR_IN_STMT:
        scan->readonly=false;return true;
    case AST_FUNCTION_DECL:case AST_FUNCTION_EXPR: {
        SourceFunctionDeclForm decl = source_function_decl_form(scan->ctx, node);
        if(source_form(scan->ctx, node)==AST_FUNCTION_DECL)written=decl.name;
        for(int i=0;i<decl.param_count;++i)
            if(source_text_same(scan->ctx,node,source_parameter_form(scan->ctx, decl.params[i]).name,scan->name))scan->readonly=false;
        break;
    }
    case AST_MEMBER_ACCESS:
        if(source_member_access_form(scan->ctx, node).object && source_form(scan->ctx, source_member_access_form(scan->ctx, node).object)==AST_VARIABLE)
            written=source_variable_form(scan->ctx, source_member_access_form(scan->ctx, node).object).name;
        break;
    case AST_CALL_EXPR:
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
    if(!initial || source_form(ctx, initial)!=AST_FUNCTION_EXPR || !source_function_decl_form(ctx, initial).return_type ||
        !owner || (source_form(ctx, owner)!=AST_FUNCTION_EXPR && source_form(ctx, owner)!=AST_FUNCTION_DECL) ||
        visible_name(ctx,source_var_decl_form(ctx, binding).name))return false;
    SourceRecursiveBindingScan scan={ctx,binding,source_var_decl_form(ctx, binding).name,0,true,false};
    if(!source_recursive_binding_scan(initial,&scan) || !scan.readonly || !scan.referenced)return false;
    return source_recursive_binding_scan(owner,&scan) && scan.readonly;
}
