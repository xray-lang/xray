/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_function_inventory.inc.c - Complete nested Source function inventory
 */
typedef struct SourceClosureCount {
    SourceContext *ctx;
    uint32_t count, depth, defaults, helpers, comptime;
    bool yielded;
    uint32_t nested_defaults;
    SourceLoop *loop;
    bool in_cleanup, validate_loop_labels;
} SourceClosureCount;

typedef struct SourceLabelledChildren {
    SourceClosureCount *scan;
    AstNode *body;
    SourceLoop *body_loop;
} SourceLabelledChildren;

static bool count_closures(AstNode *node, void *pointer);
static bool count_labelled_child(AstNode *child, void *pointer) {
    SourceLabelledChildren *children = pointer;
    SourceClosureCount *scan = children->scan;
    SourceLoop *previous = scan->loop;
    if (child == children->body) scan->loop = children->body_loop;
    bool ok = count_closures(child, scan);
    scan->loop = previous;
    return ok;
}
static AstNode *source_labelled_loop_body(AstNode *node) {
    switch (node->type) {
    case AST_WHILE_STMT: return node->as.while_stmt.body;
    case AST_FOR_STMT: return node->as.for_stmt.body;
    case AST_FOR_IN_STMT: return node->as.for_in_stmt.body;
    default: return NULL;
    }
}
static bool count_closure_children(AstNode *node, SourceClosureCount *scan, bool function) {
    if (!scan->validate_loop_labels) return xr_ast_for_each_child(node, count_closures, scan);
    SourceLoop *outside = scan->loop;
    bool outside_cleanup = scan->in_cleanup;
    bool separate = function || node->type == AST_DEFER_STMT || node->type == AST_COMPTIME_EXPR;
    SourceLoop *active = separate ? NULL : outside;
    bool in_cleanup = separate ? node->type == AST_DEFER_STMT : outside_cleanup;
    const char *label = source_loop_label(node);
    if (!source_loop_label_allowed(scan->ctx, node, active, label)) return false;
    const char *target = source_loop_exit_label(node);
    if (target && !source_loop_target(scan->ctx, node, active, target))
        return source_loop_exit_failure(scan->ctx, node, in_cleanup, target);

    scan->loop = active;
    scan->in_cleanup = in_cleanup;
    SourceLoop frame = {.parent=active,.label=label};
    SourceLabelledChildren children = {scan,source_labelled_loop_body(node),&frame};
    /* A label can be used by the body, never by the condition, step or collection. */
    bool ok = label ? xr_ast_for_each_child(node, count_labelled_child, &children) :
        xr_ast_for_each_child(node, count_closures, scan);
    scan->loop = outside;
    scan->in_cleanup = outside_cleanup;
    return ok;
}
static bool count_closures(AstNode *node, void *pointer) {
    SourceClosureCount *scan = pointer;
    if (!node) return true;
    if (!((scan->ctx)->diagnostic.status == XR_XIR_OK)) return false;
    if (!source_error_syntax(scan->ctx, node)) return false;
    /* A module-level declaration is a direct child of the program node, at depth one. */
    bool closure = node->type == AST_FUNCTION_EXPR || node->type == AST_DEFER_STMT || node->type == AST_SCOPE_BLOCK ||
        (node->type == AST_FUNCTION_DECL && scan->depth > 1);
    if (scan->depth == 128 || (closure && scan->count == scan->ctx->compile.limits.functions))
        return source_fail(scan->ctx,node,XR_XIR_BUDGET,"closure declaration budget exhausted");
    if (closure) ++scan->count;
    if(node->type==AST_PROVIDE_BLOCK) {
        int count=node->as.provide_block.count;
        if(count<1 || (uint32_t)count>scan->ctx->compile.limits.functions-scan->count)
            return source_fail(scan->ctx,node,XR_XIR_BUDGET,"task binding cleanup declaration budget exhausted");
        scan->count+=(uint32_t)count;
    }
    bool function=node->type==AST_FUNCTION_EXPR || node->type==AST_FUNCTION_DECL || node->type==AST_METHOD_DECL;
    bool outer_yield=scan->yielded;if(function) scan->yielded=false;
    if(node->type==AST_YIELD_STMT) scan->yielded=true;
    if (node->type==AST_COMPTIME_EXPR) {
        if (scan->comptime==scan->ctx->compile.limits.functions)
            return source_fail(scan->ctx,node,XR_XIR_BUDGET,"comptime helper capacity exhausted");
        ++scan->comptime;
    }
    if (node->type == AST_MEMBER_ACCESS || node->type == AST_FOR_IN_STMT) {
        if (scan->helpers == UINT32_MAX)
            return source_fail(scan->ctx,node,XR_XIR_BUDGET,"synthetic helper capacity exhausted");
        ++scan->helpers;
    }
    XrParamNode **parameters = node->type == AST_FUNCTION_DECL ? node->as.function_decl.params :
        node->type == AST_METHOD_DECL ? node->as.method_decl.params : NULL;
    int count = node->type == AST_FUNCTION_DECL ? node->as.function_decl.param_count :
        node->type == AST_METHOD_DECL ? node->as.method_decl.param_count : 0;
    for (int p = 0; p < count; ++p) {
        if (!((scan->ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (parameters[p]->default_value) {
            if (scan->defaults == scan->ctx->compile.limits.functions)
                return source_fail(scan->ctx, node, XR_XIR_BUDGET, "default argument function budget exhausted");
            ++scan->defaults;
            if(node->type==AST_FUNCTION_DECL&&closure)++scan->nested_defaults;
        }
    }
    ++scan->depth;
    bool ok = count_closure_children(node, scan, function);
    --scan->depth;
    if(closure && function && scan->yielded) {
        if(scan->count==scan->ctx->compile.limits.functions)
            return source_fail(scan->ctx,node,XR_XIR_BUDGET,"generator factory inventory exhausted");
        ++scan->count;
    }
    if((node->type==AST_METHOD_DECL || (node->type==AST_FUNCTION_DECL && !closure)) && scan->yielded) {
        if(scan->helpers==UINT32_MAX)
            return source_fail(scan->ctx,node,XR_XIR_BUDGET,"generator method factory inventory exhausted");
        ++scan->helpers;
    }
    if(function) scan->yielded=outer_yield;
    return ok || source_fail(scan->ctx,node,XR_XIR_BAD_STRUCTURE,"unknown source declaration shape");
}
/* Code after return, throw, break or continue never runs and has no control-flow edge, so it is dropped.
 * Closures in it are rejected because their declarations are counted ahead of lowering and must each be lowered. */
static bool source_unreachable_statement(SourceContext *ctx, AstNode *node) {
    SourceClosureCount scan = {.ctx=ctx,.depth=2,.loop=ctx->loop,
        .in_cleanup=ctx->identities[ctx->function].cleanup_owner != 0,.validate_loop_labels=true};
    if (!count_closures(node, &scan)) return false;
    if (scan.count || scan.comptime) return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "closures or comptime in unreachable statements are not admitted");
    return true;
}
static bool source_comptime_inventory(SourceContext *ctx,uint32_t count,uint32_t *capacity) {
    if (!count) return true;
    if (count>UINT32_MAX-*capacity)
        return source_fail(ctx,NULL,XR_XIR_BUDGET,"comptime function capacity overflow");
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    *capacity+=count;ctx->comptime_capacity=count;return true;
}
