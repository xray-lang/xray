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
    uint32_t nested_defaults;
    SourceLoop *loop;
    bool in_cleanup, validate_loop_labels;
} SourceClosureCount;

typedef struct SourceLabelledChildren {
    SourceClosureCount *scan;
    SourceNode *body;
    SourceLoop *body_loop;
} SourceLabelledChildren;

static bool count_closures(SourceNode *node, void *pointer);
static bool count_labelled_child(SourceNode *child, void *pointer) {
    SourceLabelledChildren *children = pointer;
    SourceClosureCount *scan = children->scan;
    SourceLoop *previous = scan->loop;
    if (child == children->body) scan->loop = children->body_loop;
    bool ok = count_closures(child, scan);
    scan->loop = previous;
    return ok;
}
static SourceNode *source_labelled_loop_body(const SourceContext *ctx, SourceNode *node) {
    if (source_is(node, XR_HIR_NODE_FOR_IN)) return source_for_in_stmt_form(ctx, node).body;
    if (source_is_while(node)) return source_while_stmt_form(ctx, node).body;
    return source_is_counted_loop(node) ? source_for_stmt_form(ctx, node).body : NULL;
}
static bool count_closure_children(SourceNode *node, SourceClosureCount *scan, bool function) {
    if (!scan->validate_loop_labels) return source_each_child(scan->ctx, node, count_closures, scan);
    SourceLoop *outside = scan->loop;
    bool outside_cleanup = scan->in_cleanup;
    bool separate = function || source_is(node, XR_HIR_NODE_DEFER) || source_is(node, XR_HIR_NODE_COMPTIME);
    SourceLoop *active = separate ? NULL : outside;
    bool in_cleanup = separate ? source_is(node, XR_HIR_NODE_DEFER) : outside_cleanup;
    const char *label = source_loop_label(scan->ctx, node);
    if (!source_loop_label_allowed(scan->ctx, node, active, label)) return false;
    const char *target = source_loop_exit_label(scan->ctx, node);
    if (target && !source_loop_target(scan->ctx, node, active, target))
        return source_loop_exit_failure(scan->ctx, node, in_cleanup, target);

    scan->loop = active;
    scan->in_cleanup = in_cleanup;
    SourceLoop frame = {.parent=active,.label=label};
    SourceLabelledChildren children = {scan,source_labelled_loop_body(scan->ctx, node),&frame};
    /* A label can be used by the body, never by the condition, step or collection. */
    bool ok = label ? source_each_child(scan->ctx, node, count_labelled_child, &children) :
        source_each_child(scan->ctx, node, count_closures, scan);
    scan->loop = outside;
    scan->in_cleanup = outside_cleanup;
    return ok;
}
static bool count_closures(SourceNode *node, void *pointer) {
    SourceClosureCount *scan = pointer;
    if (!node) return true;
    if (!((scan->ctx)->diagnostic.status == XR_XIR_OK)) return false;
    /* A module-level declaration is a direct child of the program node, at depth one. */
    bool closure = source_is(node, XR_HIR_NODE_CLOSURE) ||
        (source_item(scan->ctx, node) == XR_HIR_DEF_FUNCTION && scan->depth > 1);
    if (scan->depth == 128 || (closure && scan->count == scan->ctx->compile.limits.functions))
        return source_fail(scan->ctx,node,XR_XIR_BUDGET,"closure declaration budget exhausted");
    if (closure) ++scan->count;
    bool function=source_is(node, XR_HIR_NODE_CLOSURE) || source_item(scan->ctx, node) == XR_HIR_DEF_FUNCTION || source_is_method(scan->ctx, node);
    bool generator=function && source_yields(scan->ctx, node);
    if (source_is(node, XR_HIR_NODE_COMPTIME)) {
        if (scan->comptime==scan->ctx->compile.limits.functions)
            return source_fail(scan->ctx,node,XR_XIR_BUDGET,"comptime helper capacity exhausted");
        ++scan->comptime;
    }
    /* At most one dispatch witness for the method that an override replaces. */
    if (source_is_member(scan->ctx, node) ||
        (source_is_method(scan->ctx, node) && (source_definition(scan->ctx, node)->flags & XR_HIR_DEF_OVERRIDE))) {
        if (scan->helpers == UINT32_MAX)
            return source_fail(scan->ctx,node,XR_XIR_BUDGET,"synthetic helper capacity exhausted");
        ++scan->helpers;
    }
    SourceParameter **parameters = source_item(scan->ctx, node) == XR_HIR_DEF_FUNCTION ? source_function_decl_form(scan->ctx, node).params :
        source_is_method(scan->ctx, node) ? source_method_decl_form(scan->ctx, node).params : NULL;
    int count = source_item(scan->ctx, node) == XR_HIR_DEF_FUNCTION ? source_function_decl_form(scan->ctx, node).param_count :
        source_is_method(scan->ctx, node) ? source_method_decl_form(scan->ctx, node).param_count : 0;
    for (int p = 0; p < count; ++p) {
        if (!((scan->ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (source_parameter_form(scan->ctx, parameters[p]).default_value) {
            if (scan->defaults == scan->ctx->compile.limits.functions)
                return source_fail(scan->ctx, node, XR_XIR_BUDGET, "default argument function budget exhausted");
            ++scan->defaults;
            if(source_item(scan->ctx, node) == XR_HIR_DEF_FUNCTION&&closure)++scan->nested_defaults;
        }
    }
    ++scan->depth;
    bool ok = count_closure_children(node, scan, function);
    --scan->depth;
    if(closure && generator) {
        if(scan->count==scan->ctx->compile.limits.functions)
            return source_fail(scan->ctx,node,XR_XIR_BUDGET,"generator factory inventory exhausted");
        ++scan->count;
    }
    if((source_is_method(scan->ctx, node) || (source_item(scan->ctx, node) == XR_HIR_DEF_FUNCTION && !closure)) && generator) {
        if(scan->helpers==UINT32_MAX)
            return source_fail(scan->ctx,node,XR_XIR_BUDGET,"generator method factory inventory exhausted");
        ++scan->helpers;
    }
    return ok || source_fail(scan->ctx,node,XR_XIR_BAD_STRUCTURE,"unknown source declaration shape");
}
/* Code after return, throw, break or continue never runs and has no control-flow edge, so it is dropped.
 * Closures in it are rejected because their declarations are counted ahead of lowering and must each be lowered. */
static bool source_unreachable_statement(SourceContext *ctx, SourceNode *node) {
    SourceClosureCount scan = {.ctx=ctx,.depth=2,.loop=ctx->loop,
        .in_cleanup=ctx->bodies[ctx->function].cleanup_depth != 0,.validate_loop_labels=true};
    if (!count_closures(node, &scan)) return false;
    if (scan.count || scan.comptime) return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "a function value or `comptime` in a statement that can never run is not supported");
    return true;
}
static bool source_comptime_inventory(SourceContext *ctx,uint32_t count,uint32_t *capacity) {
    if (!count) return true;
    if (count>UINT32_MAX-*capacity)
        return source_fail(ctx,NULL,XR_XIR_BUDGET,"comptime function capacity overflow");
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    *capacity+=count;ctx->comptime_capacity=count;return true;
}
