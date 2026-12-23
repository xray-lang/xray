/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_made.inc.c - Nodes that no program text wrote
 */
static AstNode *source_make_node(SourceContext *ctx, AstNodeType type, SourceSpan at) {
    AstNode *node = source_alloc(ctx, 1, sizeof(*node));
    if (node) *node = (AstNode){.type=type,.line=at.line,.column=at.column,.end_line=at.end_line,.end_column=at.end_column};
    return node;
}
/* The start of a node without its end. */
static SourceSpan source_start(const SourceContext *ctx, const SourceNode *node) {
    SourceSpan at = source_span(ctx, node);
    return (SourceSpan){.line=at.line,.column=at.column};
}
static SourceNode *source_make_site(SourceContext *ctx, const SourceNode *like) {
    return (SourceNode *)source_make_node(ctx, AST_CALL_EXPR, source_start(ctx, like));
}
static SourceNode *source_make_call(SourceContext *ctx, SourceSpan at, SourceSpan name_at, SourceNode *object, const char *name) {
    AstNode *call = source_make_node(ctx, AST_CALL_EXPR, at), *member = source_make_node(ctx, AST_MEMBER_ACCESS, name_at);
    if (!call || !member) return NULL;
    member->as.member_access.object = (AstNode *)object;
    member->as.member_access.name = (char *)name;
    call->as.call_expr.callee = member;
    return (SourceNode *)call;
}
static SourceNode *source_make_integer(SourceContext *ctx, uint64_t bits) {
    AstNode *node = source_make_node(ctx, AST_LITERAL_INT, (SourceSpan){0});
    if (node) node->as.literal.int_bits = bits;
    return (SourceNode *)node;
}
static SourceNode *source_make_function(SourceContext *ctx, SourceNode *body) {
    AstNode *node = source_make_node(ctx, AST_FUNCTION_DECL, source_start(ctx, body));
    if (node) node->as.function_decl.body = (AstNode *)body;
    return (SourceNode *)node;
}
static SourceNode *source_make_statement(SourceContext *ctx, SourceNode *expression) {
    AstNode *node = source_make_node(ctx, AST_EXPR_STMT, source_start(ctx, expression));
    if (node) node->as.expr_stmt = (AstNode *)expression;
    return (SourceNode *)node;
}
static SourceNode *source_make_block(SourceContext *ctx, SourceNode *statement) {
    AstNode *node = source_make_node(ctx, AST_BLOCK, source_start(ctx, statement));
    AstNode **statements = source_alloc(ctx, 1, sizeof(*statements));
    if (!node || !statements) return NULL;
    statements[0] = (AstNode *)statement;
    node->as.block = (BlockNode){.statements=statements,.count=1,.capacity=1};
    return (SourceNode *)node;
}
/* The method with another body or, given a name, a private static one in its place. */
static SourceNode *source_make_method(SourceContext *ctx, const SourceNode *owner, const char *name, SourceNode *body) {
    AstNode *node = source_alloc(ctx, 1, sizeof(*node));
    if (!node) return NULL;
    *node = *(const AstNode *)owner;
    if (name) node->as.method_decl = (MethodDeclNode){.name=(char *)name,.is_static=true,.is_private=true};
    node->as.method_decl.body = (AstNode *)body;
    return (SourceNode *)node;
}
static SourceNode *source_make_class(SourceContext *ctx, const SourceNode *declaration) {
    AstNode *node = source_alloc(ctx, 1, sizeof(*node));
    if (node) *node = *(const AstNode *)declaration;
    return (SourceNode *)node;
}
static void source_made_methods(SourceNode *made, SourceNode **methods, int count) {
    ((AstNode *)made)->as.class_decl.methods = (AstNode **)methods;
    ((AstNode *)made)->as.class_decl.method_count = count;
}
static SourceNode *source_make_program(SourceContext *ctx, const SourceNode *program, SourceNode **statements, int count) {
    AstNode *node = source_alloc(ctx, 1, sizeof(*node));
    if (!node) return NULL;
    *node = *(const AstNode *)program;
    node->as.program.statements = (AstNode **)statements;
    node->as.program.count = node->as.program.capacity = count;
    return (SourceNode *)node;
}
static SourceTypeRef *source_make_type(SourceContext *ctx, const char *name, SourceTypeRef **arguments, int count,
    const SourceNode *at) {
    XrTypeRef *type = source_alloc(ctx, 1, sizeof(*type));
    if (type) *type = (XrTypeRef){.kind=XR_TREF_GENERIC,.name=name,.children=(XrTypeRef **)arguments,.nchildren=count,
        .line=source_span(ctx, at).line,.column=source_span(ctx, at).column};
    return (SourceTypeRef *)type;
}
static SourceGenericParameter *source_make_type_parameter(SourceContext *ctx, const char *name) {
    XrGenericParam *parameter = source_alloc(ctx, 1, sizeof(*parameter));
    if (parameter) parameter->name = (char *)name;
    return (SourceGenericParameter *)parameter;
}
