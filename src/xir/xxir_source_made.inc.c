/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_made.inc.c - Rows that no program text wrote
 */
static SourceMade *source_make_node(SourceContext *ctx, XrHirNodeKind kind, SourceSpan at, uint32_t count) {
    SourceMade *made = source_alloc(ctx, 1, sizeof(*made));
    SourceNode **children = count ? source_alloc(ctx, count, sizeof(*children)) : NULL;
    if (!made || (count && !children)) return NULL;
    *made = (SourceMade){.node = {{.kind = kind, .flags = SOURCE_MADE, .count = count}}, .span = at, .children = children};
    return made;
}
/* A row that differs from one that exists. */
static SourceMade *source_make_like(SourceContext *ctx, const SourceNode *like, uint32_t count) {
    SourceMade *made = source_make_node(ctx, (XrHirNodeKind)like->row.kind, source_span(ctx, like), count);
    if (!made) return NULL;
    const SourceMade *original = source_made(like);
    made->node.row = like->row;
    made->node.row.flags |= SOURCE_MADE;
    made->node.row.count = count;
    if (original) {
        made->name = original->name;
        made->definition = original->definition;
    }
    for (uint32_t i = 0; i < count; ++i) made->children[i] = source_child(ctx, like, i);
    return made;
}
/* The start of a node without its end. */
static SourceSpan source_start(const SourceContext *ctx, const SourceNode *node) {
    SourceSpan at = source_span(ctx, node);
    return (SourceSpan){.line=at.line,.column=at.column};
}
static SourceNode *source_make_site(SourceContext *ctx, const SourceNode *like) {
    return (SourceNode *)source_make_node(ctx, XR_HIR_NODE_CALL, source_start(ctx, like), 0);
}
static SourceNode *source_make_call(SourceContext *ctx, SourceSpan at, SourceSpan name_at, SourceNode *object, const char *name) {
    SourceMade *call = source_make_node(ctx, XR_HIR_NODE_CALL, at, 1);
    SourceMade *member = source_make_node(ctx, XR_HIR_NODE_FIELD, name_at, 1);
    if (!call || !member) return NULL;
    member->children[0] = object;
    member->name = name;
    call->children[0] = &member->node;
    return &call->node;
}
static SourceNode *source_make_integer(SourceContext *ctx, uint64_t bits) {
    SourceMade *made = source_make_node(ctx, XR_HIR_NODE_INT, (SourceSpan){0}, 0);
    if (made) made->bits = bits;
    return (SourceNode *)made;
}
static SourceNode *source_make_around(SourceContext *ctx, XrHirNodeKind kind, SourceNode *held) {
    SourceMade *made = source_make_node(ctx, kind, source_start(ctx, held), 1);
    if (made) made->children[0] = held;
    return (SourceNode *)made;
}
static SourceNode *source_make_function(SourceContext *ctx, SourceNode *body) {
    static const XrHirDefinition function = {.kind = XR_HIR_DEF_FUNCTION};
    SourceMade *made = (SourceMade *)source_make_around(ctx, XR_HIR_NODE_FUNCTION, body);
    if (made) made->definition = &function;
    return (SourceNode *)made;
}
static SourceNode *source_make_statement(SourceContext *ctx, SourceNode *expression) {
    return source_make_around(ctx, XR_HIR_NODE_EVALUATE, expression);
}
static SourceNode *source_make_block(SourceContext *ctx, SourceNode *statement) {
    return source_make_around(ctx, XR_HIR_NODE_BLOCK, statement);
}
/* The method with another body or, given a name, a private static one in its place. */
static SourceNode *source_make_method(SourceContext *ctx, const SourceNode *owner, const char *name, SourceNode *body) {
    static const XrHirDefinition helper = {.kind = XR_HIR_DEF_METHOD, .flags = XR_HIR_DEF_STATIC | XR_HIR_DEF_PRIVATE};
    SourceMade *made = source_make_like(ctx, owner, name ? 1 : owner->row.count);
    if (!made) return NULL;
    if (name) {
        made->name = name;
        made->definition = &helper;
    }
    made->children[0] = body;
    return &made->node;
}
/* The declaration with other methods after its fields. */
static SourceNode *source_make_class(SourceContext *ctx, const SourceNode *declaration, SourceNode **methods, int count) {
    const uint32_t leading = source_item_signature(ctx, declaration)->leading;
    SourceMade *made = source_make_like(ctx, declaration, leading + (uint32_t)count);
    for (int i = 0; made && i < count; ++i) made->children[leading + (uint32_t)i] = methods[i];
    return (SourceNode *)made;
}
static SourceNode *source_make_program(SourceContext *ctx, const SourceNode *program, SourceNode **statements, int count) {
    SourceMade *made = source_make_like(ctx, program, 0);
    if (!made) return NULL;
    made->children = statements;
    made->node.row.count = (uint32_t)count;
    return &made->node;
}
static SourceTypeRef *source_make_type(SourceContext *ctx, const char *name, SourceTypeRef **arguments, int count,
    const SourceNode *at) {
    SourceMadeType *made = source_alloc(ctx, 1, sizeof(*made));
    const SourceSpan span = source_span(ctx, at);
    if (made) *made = (SourceMadeType){.type = {{.kind = XR_HIR_SYNTAX_NAMED, .flags = SOURCE_MADE, .count = (uint32_t)count,
        .line = (uint32_t)span.line, .column = (uint32_t)span.column}}, .name = name, .children = arguments};
    return (SourceTypeRef *)made;
}
static SourceGenericParameter *source_make_type_parameter(SourceContext *ctx, const char *name) {
    SourceMadeParameter *made = source_alloc(ctx, 1, sizeof(*made));
    if (made) *made = (SourceMadeParameter){.parameter = {{.flags = SOURCE_MADE}}, .name = name};
    return (SourceGenericParameter *)made;
}
