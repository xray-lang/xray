/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_error_syntax.inc.c - Reject error syntax without checked semantics
 */
typedef struct SourceErrorSyntax {
    SourceContext *ctx;
    SourceNode *node;
} SourceErrorSyntax;

static bool source_error_syntax_fail(SourceErrorSyntax *scan, int line, int column,
                                     const char *message) {
    bool fresh = scan->ctx->diagnostic.status == XR_XIR_OK;
    source_fail(scan->ctx, scan->node, XR_XIR_BAD_STRUCTURE, message);
    if (fresh && line > 0 && column > 0) {
        scan->ctx->diagnostic.line = line;
        scan->ctx->diagnostic.column = column;
    }
    return false;
}

static bool source_error_clause(SourceErrorSyntax *scan, const SourceThrowsClause *clause) {
    if (clause->syntax == XR_THROWS_OMITTED || clause->syntax == XR_THROWS_ERASED ||
        (clause->syntax == XR_THROWS_TYPED && clause->type)) return true;
    return source_error_syntax_fail(scan, clause->line, clause->column,
        "throws clause is not yet supported by the compiler");
}

static bool source_error_type(const SourceTypeRef *type, void *pointer) {
    SourceErrorSyntax *scan = pointer;
    const SourceThrowsClause clause = source_type_ref_form(scan->ctx, type).throws_clause;
    if (!((scan->ctx)->diagnostic.status == XR_XIR_OK) || !source_error_clause(scan, &clause))
        return false;
    return scan->ctx->diagnostic.status == XR_XIR_OK;
}

/* Declaration inventory visits unreachable bodies and unused declarations too.
 * Reject before semantic construction so no consumer can erase a new clause. */
static bool source_error_syntax(SourceContext *ctx, SourceNode *node) {
    SourceErrorSyntax scan = {ctx, node};
    SourceThrowsClause clause = {.syntax = XR_THROWS_OMITTED};
    switch (source_form(ctx, node)) {
    case AST_FUNCTION_DECL: case AST_FUNCTION_EXPR:
        clause = source_function_decl_form(ctx, node).throws_clause; break;
    case AST_METHOD_DECL:
        clause = source_method_decl_form(ctx, node).throws_clause; break;
    case AST_INTERFACE_METHOD:
        clause = source_interface_method_form(ctx, node).throws_clause; break;
    case AST_TRY_EXPR:
        if (source_try_expr_form(ctx, node).mode == XR_TRY_ASSERT ||
            source_try_expr_form(ctx, node).mode == XR_TRY_OPTIONAL) return true;
        return source_error_syntax_fail(&scan, source_span(ctx, node).line, source_span(ctx, node).column,
            source_try_expr_form(ctx, node).mode == XR_TRY_OPTIONAL ? "try? expressions are not yet supported by the compiler" :
            source_try_expr_form(ctx, node).mode == XR_TRY_ASSERT ? "try! expressions are not yet supported by the compiler" :
            "try expressions are not yet supported by the compiler");
    default: break;
    }
    if (!source_error_clause(&scan, &clause)) return false;
    if (!source_each_type_ref(ctx, node, source_error_type, &scan))
        return ctx->diagnostic.status != XR_XIR_OK ? false :
            source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "error syntax type traversal failed");
    return true;
}
