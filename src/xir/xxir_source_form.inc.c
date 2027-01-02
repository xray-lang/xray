/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_form.inc.c - Reading one row of the program tree
 *
 * KEY CONCEPT:
 *   Every form is taken from the rows of the tree alone. A row that the
 *   constructor made keeps its own children, name and position.
 */
static const char *source_tree_text(const SourceContext *ctx, XrHirTextId text) {
    const XrHirTreeView *view = &ctx->tree->view;
    return text ? view->bytes + view->texts[text - 1].offset : NULL;
}
static const SourceMade *source_made(const SourceNode *node) {
    return node->row.flags & SOURCE_MADE ? (const SourceMade *)node : NULL;
}
static uint32_t source_row_ordinal(const SourceContext *ctx, const SourceNode *node) {
    XR_DCHECK(&node->row >= ctx->tree->view.nodes && &node->row < ctx->tree->view.nodes + ctx->tree->view.node_count,
        "a node belongs to the tree of its construction");
    return (uint32_t)(&node->row - ctx->tree->view.nodes);
}
static SourceNode **source_children(const SourceContext *ctx, const SourceNode *node) {
    const SourceMade *made = source_made(node);
    return made ? made->children : (SourceNode **)ctx->tree->links + node->row.first;
}
static SourceNode *source_child(const SourceContext *ctx, const SourceNode *node, uint32_t index) {
    return index < node->row.count ? source_children(ctx, node)[index] : NULL;
}
/* What a node is, or would be if its name meant something. */
static uint32_t source_kind(const SourceNode *node) {
    return node->row.kind == XR_HIR_NODE_POISON ? xr_hir_poison_kind(node->row.data) : node->row.kind;
}
static const XrHirDefinition *source_definition(const SourceContext *ctx, const SourceNode *node) {
    static const XrHirDefinition none = {0};
    const SourceMade *made = source_made(node);
    if (made && made->definition) return made->definition;
    return node->row.data && node->row.kind != XR_HIR_NODE_POISON ? &ctx->tree->view.definitions[node->row.data - 1] : &none;
}
static const char *source_definition_name(const SourceContext *ctx, const SourceNode *node) {
    const SourceMade *made = source_made(node);
    return made && made->name ? made->name : source_tree_text(ctx, source_definition(ctx, node)->name);
}
/* Where a name was written; line zero for a name that the parser made up. */
static XrNameSpan source_definition_span(const SourceContext *ctx, const SourceNode *node) {
    const XrHirSpan at = source_definition(ctx, node)->range;
    return (XrNameSpan){(int)at.line, (int)at.column};
}
static const XrHirSignature *source_item_signature(const SourceContext *ctx, const SourceNode *node) {
    static const XrHirSignature none = {0};
    uint32_t row = source_definition(ctx, node)->signature;
    return row ? &ctx->tree->view.signatures[row - 1] : &none;
}
static SourceTypeRef *source_written_type(const SourceContext *ctx, XrHirSyntaxId type) {
    return type ? (SourceTypeRef *)&ctx->tree->view.types[type - 1] : NULL;
}
static SourceTypeRef **source_type_children(const SourceContext *ctx, const SourceTypeRef *type) {
    return type->row.flags & SOURCE_MADE ? ((const SourceMadeType *)type)->children :
        (SourceTypeRef **)ctx->tree->links + type->row.first;
}
static SourceTypeRef **source_type_list(const SourceContext *ctx, XrHirSyntaxId list, int *count) {
    const SourceTypeRef *row = source_written_type(ctx, list);
    *count = row ? (int)row->row.count : 0;
    return *count ? source_type_children(ctx, row) : NULL;
}
static XrNameSpan source_member_span(const SourceContext *ctx, const SourceNode *node) {
    return node->row.member && !source_made(node) ? ctx->tree->name_spans[node->row.member - 1] : (XrNameSpan){0};
}
static const char *source_written_member(const SourceContext *ctx, const SourceNode *node) {
    const SourceMade *made = source_made(node);
    if (made) return made->name;
    return node->row.member ? ctx->tree->names[node->row.member - 1] : NULL;
}
/* The name written where a value, a place or a binding stands. */
static const char *source_written_name(const SourceContext *ctx, const SourceNode *node) {
    return node->row.kind == XR_HIR_NODE_POISON ? source_written_member(ctx, node) : source_definition_name(ctx, node);
}

/* ---- Positions ---- */

static SourceSpan source_span(const SourceContext *ctx, const SourceNode *node) {
    const SourceMade *made = source_made(node);
    if (made) return made->span;
    const XrHirSpan *span = &ctx->tree->view.spans[source_row_ordinal(ctx, node)];
    return (SourceSpan){(int)span->line, (int)span->column, (int)span->end_line, (int)span->end_column};
}
/* The module whose text has a node. One that is written nowhere is about the
 * module that is being built. */
static uint32_t source_node_module(const SourceContext *ctx, const SourceNode *node) {
    const SourceMade *made = source_made(node);
    if (made) return made->span.line ? made->module : ctx->module;
    const XrHirTreeView *view = &ctx->tree->view;
    const XrHirId id = source_row_ordinal(ctx, node) + 1;
    for (uint32_t m = 0; m < view->module_count; ++m)
        if (id >= view->modules[m].first_node && id - view->modules[m].first_node < view->modules[m].node_count) return m;
    XR_DCHECK(false, "a written node belongs to a module");
    return ctx->module;
}
static uint32_t source_type_module(const SourceContext *ctx, const SourceTypeRef *type) {
    if (type->row.flags & SOURCE_MADE) return ((const SourceMadeType *)type)->module;
    const XrHirTreeView *view = &ctx->tree->view;
    const XrHirSyntaxId id = (XrHirSyntaxId)(&type->row - view->types) + 1;
    for (uint32_t m = 0; m < view->module_count; ++m)
        if (id >= view->modules[m].first_type && id - view->modules[m].first_type < view->modules[m].type_count) return m;
    XR_DCHECK(false, "a written type belongs to a module");
    return ctx->module;
}
/* Where a value starts in the text. A word like `copy` is written there. */
static XrHirSpan source_value_start(const SourceContext *ctx, XrHirId value) {
    const XrHirTreeView *view = &ctx->tree->view;
    for (;;) {
        const XrHirNode *row = &view->nodes[value - 1];
        const XrHirId holder = row->kind == XR_HIR_NODE_HELD ? row->data : 0;
        const XrHirId next = holder ? view->links[view->nodes[holder - 1].first] :
            row->count && row->kind != XR_HIR_NODE_REFERENCE ? view->links[row->first] : 0;
        if (!next) return view->spans[value - 1];
        value = next;
    }
}
static uint32_t source_origin(const SourceContext *ctx, const SourceNode *node) {
    (void)ctx;
    return node->row.origin;
}

/* ---- Kinds ---- */

static bool source_is(const SourceNode *node, XrHirNodeKind kind) {
    return source_kind(node) == (uint32_t)kind;
}
/* The operator of a row, or XR_HIR_OPERATOR_COUNT when it has none. */
static uint32_t source_operator(const SourceNode *node) {
    const uint32_t kind = node->row.kind;
    return kind == XR_HIR_NODE_BINARY || kind == XR_HIR_NODE_LOGICAL || kind == XR_HIR_NODE_UNARY ?
        node->row.data : XR_HIR_OPERATOR_COUNT;
}
static bool source_is_arithmetic(const SourceNode *node) {
    return source_operator(node) <= XR_HIR_SHIFT_RIGHT;
}
/* A name on its own: a value that is read or a pattern that binds. */
static bool source_is_name(const SourceNode *node) {
    return source_is(node, XR_HIR_NODE_NAME) || (source_is(node, XR_HIR_NODE_REFERENCE) && !node->row.count);
}
/* What follows a dot, whether or not the tree already knows what it names. */
static bool source_is_member(const SourceContext *ctx, const SourceNode *node) {
    (void)ctx;
    return source_is(node, XR_HIR_NODE_FIELD) || (source_is(node, XR_HIR_NODE_REFERENCE) && node->row.count);
}
static bool source_is_index(const SourceContext *ctx, const SourceNode *node) {
    (void)ctx;
    return source_is(node, XR_HIR_NODE_INDEX);
}
static bool source_is_array(const SourceNode *node) {
    return source_is(node, XR_HIR_NODE_ARRAY) || source_is(node, XR_HIR_NODE_ARRAY_REPEAT);
}
static bool source_is_super_call(const SourceContext *ctx, const SourceNode *node) {
    const SourceNode *callee = source_child(ctx, node, 0);
    return source_is(node, XR_HIR_NODE_CALL) && callee && callee->row.kind == XR_HIR_NODE_SUPER;
}
/* `super.m()`, as opposed to the constructor call `super()`. */
static bool source_is_super_method_call(const SourceContext *ctx, const SourceNode *node) {
    return source_is_super_call(ctx, node) && source_child(ctx, node, 0)->row.member;
}
/* A type with type arguments, called or in front of a static member. */
static bool source_is_construction(const SourceContext *ctx, const SourceNode *node) {
    if (!source_is(node, XR_HIR_NODE_CALL)) return source_is(node, XR_HIR_NODE_TYPE_NAME);
    const SourceNode *callee = source_child(ctx, node, 0);
    return callee && callee->row.kind == XR_HIR_NODE_TYPE_NAME && callee->row.flags & XR_HIR_FLAG_SYNTHESIZED;
}
static bool source_is_call(const SourceContext *ctx, const SourceNode *node) {
    return source_is(node, XR_HIR_NODE_CALL) && !source_is_super_call(ctx, node) && !source_is_construction(ctx, node);
}
/* A call of a function or a method, not of a constructor. */
static bool source_runs_callable(const SourceContext *ctx, const SourceNode *node) {
    return source_is_call(ctx, node) || source_is_super_method_call(ctx, node);
}
/* What an assignment stores to: a name or `this`, a member or an element. */
static bool source_is_name_assignment(const SourceContext *ctx, const SourceNode *node) {
    const SourceNode *place = source_child(ctx, node, 0);
    return source_is(node, XR_HIR_NODE_ASSIGN) && (!place || source_is_name(place) || source_is(place, XR_HIR_NODE_THIS));
}
static bool source_writes_element(const SourceContext *ctx, const SourceNode *node) {
    const SourceNode *place = source_child(ctx, node, 0);
    return place && source_is(place, XR_HIR_NODE_INDEX);
}
static bool source_is_index_assignment(const SourceContext *ctx, const SourceNode *node) {
    return source_is(node, XR_HIR_NODE_ASSIGN) && source_writes_element(ctx, node);
}
static bool source_is_member_assignment(const SourceContext *ctx, const SourceNode *node) {
    return source_is(node, XR_HIR_NODE_ASSIGN) && !source_is_name_assignment(ctx, node) &&
        !source_is_index_assignment(ctx, node);
}
static bool source_is_step(const SourceNode *node) {
    return source_is(node, XR_HIR_NODE_UPDATE) && node->row.flags & XR_HIR_FLAG_STEP;
}
static bool source_is_compound(const SourceNode *node) {
    return source_is(node, XR_HIR_NODE_UPDATE) && !(node->row.flags & XR_HIR_FLAG_STEP);
}
/* `for (a; b; c)` is a loop, inside a block when `a` is there. */
static bool source_is_counted_loop(const SourceNode *node) {
    return (source_is(node, XR_HIR_NODE_BLOCK) || source_is(node, XR_HIR_NODE_LOOP)) &&
        node->row.flags & XR_HIR_FLAG_COUNTED;
}
static bool source_is_block(const SourceNode *node) {
    return source_is(node, XR_HIR_NODE_BLOCK) && !source_is_counted_loop(node);
}
static bool source_is_while(const SourceNode *node) {
    return source_is(node, XR_HIR_NODE_LOOP) && !source_is_counted_loop(node);
}
static bool source_is_variable(const SourceContext *ctx, const SourceNode *node) {
    return source_is(node, XR_HIR_NODE_BIND) && source_definition(ctx, node)->flags & XR_HIR_DEF_MUTABLE;
}
static bool source_is_constant(const SourceContext *ctx, const SourceNode *node) {
    return source_is(node, XR_HIR_NODE_BIND) && !(source_definition(ctx, node)->flags & XR_HIR_DEF_MUTABLE);
}
/* A destructuring that starts variables and not one that assigns them. */
static bool source_is_destructure_binding(const SourceNode *node) {
    return source_is(node, XR_HIR_NODE_DESTRUCTURE) && node->row.flags & XR_HIR_FLAG_DECLARES;
}
/* What stores to a place and gives no value. */
static bool source_is_assignment(const SourceNode *node) {
    return source_is(node, XR_HIR_NODE_ASSIGN) || source_is(node, XR_HIR_NODE_UPDATE) ||
        (source_is(node, XR_HIR_NODE_DESTRUCTURE) && !source_is_destructure_binding(node));
}
/* A statement that may stand where a value is expected and has none. */
static bool source_is_unvalued(const SourceNode *node) {
    return source_is_assignment(node) || source_is(node, XR_HIR_NODE_DISCARD);
}
static bool source_is_variant_pattern(const SourceNode *node) {
    return source_is(node, XR_HIR_NODE_VARIANT_SHAPE) && !(node->row.flags & XR_HIR_FLAG_PATH);
}
static bool source_is_value_pattern(const SourceNode *node) {
    return source_is(node, XR_HIR_NODE_VALUE) ||
        (source_is(node, XR_HIR_NODE_VARIANT_SHAPE) && node->row.flags & XR_HIR_FLAG_PATH);
}
/* What a declaration declares, or XR_HIR_DEF_NONE for any other row. */
static uint32_t source_item(const SourceContext *ctx, const SourceNode *node) {
    const uint32_t kind = source_kind(node);
    return kind == XR_HIR_NODE_FUNCTION || kind == XR_HIR_NODE_TYPE || kind == XR_HIR_NODE_MEMBER ?
        source_definition(ctx, node)->kind : XR_HIR_DEF_NONE;
}
static bool source_is_member_function(const SourceContext *ctx, const SourceNode *node) {
    const uint32_t item = source_item(ctx, node);
    return item == XR_HIR_DEF_METHOD || item == XR_HIR_DEF_CONSTRUCTOR;
}
static bool source_is_interface_method(const SourceContext *ctx, const SourceNode *node) {
    if (!source_is_member_function(ctx, node)) return false;
    const XrHirDefId owner = source_definition(ctx, node)->parent;
    return owner && ctx->tree->view.definitions[owner - 1].kind == XR_HIR_DEF_INTERFACE;
}
static bool source_is_method(const SourceContext *ctx, const SourceNode *node) {
    return source_is_member_function(ctx, node) && !source_is_interface_method(ctx, node);
}
static bool source_operator_body(const SourceContext *ctx, uint32_t function) {
    if (!ctx->bodies || function >= ctx->function_capacity) return false;
    const SourceNode *node = ctx->bodies[function].node;
    return node && source_item(ctx, node) == XR_HIR_DEF_METHOD && source_definition(ctx, node)->operator_code;
}
/* The one name that a statement declares. */
static const char *source_declared_name(const SourceContext *ctx, const SourceNode *node) {
    const uint32_t kind = source_kind(node);
    return kind == XR_HIR_NODE_BIND || kind == XR_HIR_NODE_FUNCTION || kind == XR_HIR_NODE_TYPE ?
        source_definition_name(ctx, node) : NULL;
}
static bool source_is_exported(const SourceContext *ctx, const SourceNode *node) {
    switch (node->row.kind) {
    case XR_HIR_NODE_DESTRUCTURE:
        for (uint32_t i = 1; i < node->row.count; ++i) {
            const SourceNode *part = source_child(ctx, node, i);
            if (part && source_is_exported(ctx, part)) return true;
        }
        return false;
    case XR_HIR_NODE_BIND: case XR_HIR_NODE_FUNCTION: case XR_HIR_NODE_TYPE:
        return source_definition(ctx, node)->flags & XR_HIR_DEF_EXPORTED;
    default: return false;
    }
}

/* ---- Written types ---- */

static uint32_t source_type_kind(const SourceTypeRef *type) {
    return type->row.kind;
}
/* A named type, alone or with type arguments. */
static bool source_is_type_name(const SourceTypeRef *type) {
    return type->row.kind == XR_HIR_SYNTAX_NAMED && !type->row.count;
}
static bool source_is_type_with_arguments(const SourceTypeRef *type) {
    return type->row.kind == XR_HIR_SYNTAX_NAMED && type->row.count;
}
static SourceTypeRefForm source_type_ref_form(const SourceContext *ctx, const SourceTypeRef *type) {
    const XrHirTypeSyntax *row = &type->row;
    const bool made = row->flags & SOURCE_MADE, callable = row->kind == XR_HIR_SYNTAX_FUNCTION;
    SourceTypeRefForm form = {.line = (int)row->line, .column = (int)row->column,
        .nchildren = (int)row->count - callable, .children = row->count ? source_type_children(ctx, type) : NULL,
        .name = made ? ((const SourceMadeType *)type)->name : source_tree_text(ctx, row->name),
        .parameter_escaping = row->flags & XR_HIR_SYNTAX_ESCAPING,
        .function_rest = row->flags & XR_HIR_SYNTAX_REST_LAST,
        .may_suspend = row->flags & XR_HIR_SYNTAX_SUSPENDS, .through_alias = row->flags & XR_HIR_SYNTAX_ALIASED,
        .lends = row->flags & XR_HIR_SYNTAX_LENDS,
        .throws_clause = {.line = (int)row->throws_line,
            .column = (int)row->throws_column},
        .name_span = row->range,
        .fixed_length_expr = row->length ? (SourceNode *)&ctx->tree->view.nodes[row->length - 1] : NULL};
    if (callable) {
        form.callable_thread = (XrCallableThreadSyntax)row->detail;
        form.throws_clause.type = form.children[form.nchildren];
        /* The result stands behind the parameters. */
        if (form.nchildren > 1) form.function_params = &ctx->tree->view.arguments[row->first_parameter];
    } else if (row->kind == XR_HIR_SYNTAX_FIXED_ARRAY) {
        form.fixed_length = (int)row->detail;
    }
    return form;
}
static SourceGenericParameterForm source_generic_parameter_form(const SourceContext *ctx, const SourceGenericParameter *parameter) {
    if (parameter->row.flags & SOURCE_MADE)
        return (SourceGenericParameterForm){.name = ((const SourceMadeParameter *)parameter)->name};
    SourceGenericParameterForm form = {.name = source_tree_text(ctx, parameter->row.name)};
    form.constraints = source_type_list(ctx, parameter->row.type, &form.constraint_count);
    return form;
}
/* A condition of a method repeats the name of a type parameter before its bounds. */
static SourceGenericParameterForm source_condition_form(const SourceContext *ctx, const SourceTypeRef *condition) {
    return (SourceGenericParameterForm){source_tree_text(ctx, condition->row.name),
        condition->row.count ? source_type_children(ctx, condition) : NULL, (int)condition->row.count};
}
static SourceGenericParameter **source_written_parameters(const SourceContext *ctx, const SourceNode *node, int *count) {
    const XrHirSignature *signature = source_item_signature(ctx, node);
    *count = (int)signature->type_parameter_count;
    return *count ? ctx->tree->parameters + signature->first_type_parameter - 1 : NULL;
}
static SourceThrowsClause source_throws(const SourceContext *ctx, const SourceNode *node) {
    const XrHirSignature *signature = source_item_signature(ctx, node);
    return (SourceThrowsClause){source_written_type(ctx, signature->throws_type),
        (int)signature->throws_position.line, (int)signature->throws_position.column};
}

/* ---- Literals ---- */

static SourceLiteralForm source_literal_form(const SourceContext *ctx, const SourceNode *node) {
    const SourceMade *made = source_made(node);
    if (made) return (SourceLiteralForm){.int_bits = made->bits};
    const XrHirNodeKind kind = (XrHirNodeKind)node->row.kind;
    if (kind == XR_HIR_NODE_NULL || kind == XR_HIR_NODE_BOOL) return (SourceLiteralForm){0};
    const XrHirLiteralValue *value = &ctx->tree->view.literals[node->row.data - 1];
    const size_t length = value->text ? ctx->tree->view.texts[value->text - 1].length : 0;
    const char *text = source_tree_text(ctx, value->text);
    SourceLiteralForm form = {0};
    switch (kind) {
    case XR_HIR_NODE_INT: case XR_HIR_NODE_FLOAT:
        form.int_overflows_i64 = value->flags & XR_HIR_LITERAL_UNSIGNED_ONLY;
        form.decimal_text = text;
        form.decimal_length = length;
        if (kind == XR_HIR_NODE_INT) form.int_bits = value->bits;
        else memcpy(&form.raw_value.float_val, &value->bits, sizeof(value->bits));
        break;
    case XR_HIR_NODE_RUNE: form.raw_value.rune_val = (uint32_t)value->bits; break;
    default:
        form.raw_value.string_val = text;
        form.string_length = length;
        break;
    }
    return form;
}
static SourceFixedBytesLiteralForm source_fixed_bytes_literal_form(const SourceContext *ctx, const SourceNode *node) {
    const XrHirLiteralValue *value = &ctx->tree->view.literals[node->row.data - 1];
    return (SourceFixedBytesLiteralForm){(const uint8_t *)source_tree_text(ctx, value->text),
        value->text ? ctx->tree->view.texts[value->text - 1].length : 0, value->flags & XR_HIR_LITERAL_NUL_TERMINATED};
}

/* ---- Expressions ---- */

static SourceNode *source_only(const SourceContext *ctx, const SourceNode *node) {
    return source_child(ctx, node, 0);
}
static SourceBinaryForm source_binary_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceBinaryForm){source_child(ctx, node, 0), source_child(ctx, node, 1)};
}
/* A left-associated arithmetic chain occupies consecutive preorder rows.
 * Stop at a conversion or an inserted node, which has its own semantics. */
static const SourceNode *source_first_arithmetic(const SourceContext *ctx, const SourceNode *node) {
    while (!source_made(node) && source_is_arithmetic(node)) {
        const SourceNode *left = source_child(ctx, node, 0);
        if (!left || &left->row != &node->row + 1 || !source_is_arithmetic(left)) break;
        node = left;
    }
    return node;
}
static const SourceNode *source_enclosing_arithmetic(const SourceNode *node) {
    return (const SourceNode *)(&node->row - 1);
}
static SourceVariableForm source_variable_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceVariableForm){source_written_name(ctx, node),
        node->row.flags & XR_HIR_FLAG_MARKED ? source_member_span(ctx, node) : (XrNameSpan){0}};
}
static SourceThisExprForm source_this_expr_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceThisExprForm){node->row.flags & XR_HIR_FLAG_MARKED ? source_member_span(ctx, node) : (XrNameSpan){0}};
}
static SourceMemberAccessForm source_member_access_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceMemberAccessForm){source_only(ctx, node), source_written_member(ctx, node), source_member_span(ctx, node)};
}
static SourceIndexGetForm source_index_get_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceIndexGetForm){source_child(ctx, node, 0), source_child(ctx, node, 1)};
}
static SourceSliceExprForm source_slice_expr_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceSliceExprForm){source_child(ctx, node, 0), source_child(ctx, node, 1), source_child(ctx, node, 2)};
}
/* The arguments of a call follow its callee. */
typedef struct SourceArgumentRows {
    SourceNode **values;
    XrCallArgAccess *accesses;
    SourceArgumentLabel *labels;
    int count;
} SourceArgumentRows;
static SourceArgumentRows source_argument_rows(const SourceContext *ctx, const SourceNode *node) {
    SourceArgumentRows rows = {.count = node->row.count ? (int)node->row.count - 1 : 0};
    if (!rows.count) return rows;
    rows.values = source_children(ctx, node) + 1;
    if (!node->row.data) return rows;
    const uint32_t first = ctx->tree->view.calls[node->row.data - 1].first_argument;
    rows.accesses = ctx->tree->accesses + first;
    for (int i = 0; i < rows.count && !rows.labels; ++i)
        if (ctx->tree->labels[first + (uint32_t)i].name) rows.labels = ctx->tree->labels + first;
    return rows;
}
static SourceCallExprForm source_call_expr_form(const SourceContext *ctx, const SourceNode *node) {
    const SourceArgumentRows rows = source_argument_rows(ctx, node);
    SourceCallExprForm form = {.callee = source_only(ctx, node), .arguments = rows.values, .arg_accesses = rows.accesses,
        .arg_labels = rows.labels, .arg_count = rows.count};
    if (node->row.data)
        form.type_args = source_type_list(ctx, ctx->tree->view.calls[node->row.data - 1].arguments, &form.type_arg_count);
    return form;
}
static SourceNewExprForm source_new_expr_form(const SourceContext *ctx, const SourceNode *node) {
    const bool names_only = node->row.kind == XR_HIR_NODE_TYPE_NAME;
    const SourceNode *callee = names_only ? node : source_only(ctx, node);
    const SourceTypeRef *type = source_written_type(ctx, callee->row.data);
    const SourceArgumentRows rows = names_only ? (SourceArgumentRows){0} : source_argument_rows(ctx, node);
    const char *name = source_tree_text(ctx, type->row.name), *module = source_tree_text(ctx, type->row.qualifier);
    return (SourceNewExprForm){.module_name = module, .class_name = module ? name + strlen(module) + 1 : name,
        .arguments = rows.values, .arg_accesses = rows.accesses, .arg_labels = rows.labels, .arg_count = rows.count,
        .type_args = type->row.count ? source_type_children(ctx, type) : NULL, .type_arg_count = (int)type->row.count,
        .is_type_namespace = names_only};
}
static SourceSuperCallForm source_super_call_form(const SourceContext *ctx, const SourceNode *node) {
    const SourceArgumentRows rows = source_argument_rows(ctx, node);
    return (SourceSuperCallForm){source_written_member(ctx, source_only(ctx, node)), rows.values, rows.accesses,
        rows.labels, rows.count};
}
static SourceFunctionRefForm source_function_ref_form(const SourceContext *ctx, const SourceNode *node) {
    SourceFunctionRefForm form = {.callee = source_only(ctx, node)};
    form.type_args = source_type_list(ctx, node->row.data, &form.type_arg_count);
    return form;
}
static SourceIsExprForm source_is_expr_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceIsExprForm){source_only(ctx, node), source_written_type(ctx, node->row.data)};
}
static SourceAsExprForm source_as_expr_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceAsExprForm){source_only(ctx, node), source_written_type(ctx, node->row.data),
        node->row.flags & XR_HIR_FLAG_SAFE};
}
static const XrHirSpan *source_ranges(const SourceContext *ctx, const SourceNode *node) {
    return node->row.data ? &ctx->tree->view.ranges[node->row.data - 1] : NULL;
}
static XrNameSpan source_range_start(const XrHirSpan *range) {
    return (XrNameSpan){(int)range->line, (int)range->column};
}
static SourceArrayLiteralForm source_array_literal_form(const SourceContext *ctx, const SourceNode *node) {
    if (node->row.kind == XR_HIR_NODE_ARRAY_REPEAT)
        return (SourceArrayLiteralForm){.repeat_value = source_child(ctx, node, 0),
            .repeat_count = source_child(ctx, node, 1), .is_repeat = true};
    return (SourceArrayLiteralForm){.elements = node->row.count ? source_children(ctx, node) : NULL,
        .element_spans = source_ranges(ctx, node), .count = (int)node->row.count};
}
static SourceTupleLiteralForm source_tuple_literal_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceTupleLiteralForm){node->row.count ? source_children(ctx, node) : NULL, (int)node->row.count};
}
static SourceMapLiteralForm source_map_literal_form(const SourceContext *ctx, const SourceNode *node) {
    SourceNode **keys = node->row.count ? source_children(ctx, node) : NULL;
    const uint32_t count = node->row.count / 2;
    return (SourceMapLiteralForm){keys, keys ? keys + count : NULL, source_ranges(ctx, node), (int)count};
}
static SourceTemplateStringForm source_template_str_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceTemplateStringForm){node->row.count ? source_children(ctx, node) : NULL, (int)node->row.count};
}
static struct SourceFieldsForm source_fields_form(const SourceContext *ctx, const SourceNode *node) {
    struct SourceFieldsForm form = {.type_path = source_only(ctx, node), .field_count = (int)node->row.count - 1};
    if (form.type_path && form.type_path->row.kind == XR_HIR_NODE_SPECIALIZE &&
        form.type_path->row.flags & XR_HIR_FLAG_SYNTHESIZED) {
        form.type_args = source_type_list(ctx, form.type_path->row.data, &form.type_arg_count);
        form.type_path = source_only(ctx, form.type_path);
    }
    if (form.field_count) {
        form.field_values = source_children(ctx, node) + 1;
        form.field_names = ctx->tree->names + node->row.data - 1;
        form.field_name_spans = ctx->tree->name_spans + node->row.data - 1;
    }
    return form;
}
static SourceStructLiteralForm source_struct_literal_form(const SourceContext *ctx, const SourceNode *node) {
    return source_fields_form(ctx, node);
}
static SourceEnumConstructForm source_enum_construct_form(const SourceContext *ctx, const SourceNode *node) {
    return source_fields_form(ctx, node);
}
static SourceAssignmentForm source_assignment_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceAssignmentForm){source_written_name(ctx, source_child(ctx, node, 0)), source_child(ctx, node, 1)};
}
static SourceMemberSetForm source_member_set_form(const SourceContext *ctx, const SourceNode *node) {
    const SourceNode *place = source_child(ctx, node, 0);
    return (SourceMemberSetForm){source_only(ctx, place), source_child(ctx, node, 1), source_written_member(ctx, place),
        source_member_span(ctx, place)};
}
/* The element that `a[i] = v` or `a[i] op= v` stores to. */
static SourceIndexSetForm source_index_set_form(const SourceContext *ctx, const SourceNode *node) {
    const SourceNode *place = source_child(ctx, node, 0), *stored = source_child(ctx, node, 1);
    return (SourceIndexSetForm){source_child(ctx, place, 0), source_child(ctx, place, 1),
        source_is_compound(node) ? source_child(ctx, stored, 1) : (SourceNode *)stored};
}
static SourceCompoundAssignmentForm source_compound_assignment_form(const SourceContext *ctx, const SourceNode *node) {
    if (node->row.kind == XR_HIR_NODE_POISON) return (SourceCompoundAssignmentForm){0};
    const SourceNode *place = source_child(ctx, node, 0), *combined = source_child(ctx, node, 1);
    SourceCompoundAssignmentForm form = {.operation = combined->row.data,
        .value = source_child(ctx, combined, 1)};
    if (source_writes_element(ctx, node)) {
        form.object = source_child(ctx, place, 0);
        form.index = source_child(ctx, place, 1);
        return form;
    }
    form.object = source_only(ctx, place);
    if (form.object) {
        form.name = source_written_member(ctx, place);
        form.name_span = source_member_span(ctx, place);
    } else {
        const SourceSpan at = source_span(ctx, place);
        form.name = source_written_name(ctx, place);
        form.name_span = (XrNameSpan){at.line, at.column};
    }
    return form;
}
static SourceIncDecForm source_inc_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceIncDecForm){source_written_name(ctx, source_child(ctx, node, 0))};
}
/* The variable that a compound assignment or a step writes, if it is not a member. */
static const char *source_written_update(const SourceContext *ctx, const SourceNode *node) {
    if (source_is_step(node)) return source_inc_form(ctx, node).name;
    const SourceCompoundAssignmentForm form = source_compound_assignment_form(ctx, node);
    return form.object ? NULL : form.name;
}
static SourceTernaryForm source_ternary_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceTernaryForm){source_child(ctx, node, 0), source_child(ctx, node, 1), source_child(ctx, node, 2)};
}
static SourceRangeForm source_range_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceRangeForm){source_child(ctx, node, 0), source_child(ctx, node, 1),
        node->row.flags & XR_HIR_FLAG_INCLUSIVE};
}
static SourceTryExprForm source_try_expr_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceTryExprForm){source_only(ctx, node),
        node->row.flags & XR_HIR_FLAG_ASSERT};
}
static SourceGoExprForm source_go_expr_form(const SourceContext *ctx, const SourceNode *node) {
    const uint32_t flags = node->row.flags;
    return (SourceGoExprForm){.expr = source_only(ctx, node), .name = source_tree_text(ctx, node->row.data),
        .linked = flags & XR_HIR_FLAG_LINKED,
        .main_domain = flags & XR_HIR_FLAG_MAIN,
        .background = flags & XR_HIR_FLAG_BACKGROUND, .pinned = flags & XR_HIR_FLAG_PINNED};
}
static SourceAwaitExprForm source_await_expr_form(const SourceContext *ctx, const SourceNode *node) {
    const uint32_t flags = node->row.flags;
    return (SourceAwaitExprForm){.expr = source_child(ctx, node, 0), .timeout = source_child(ctx, node, 1),
        .into = source_child(ctx, node, 2), .is_any = flags & XR_HIR_FLAG_ANY, .is_all = flags & XR_HIR_FLAG_ALL,
        .is_any_success = flags & XR_HIR_FLAG_ANY_SUCCESS};
}
static SourceMatchExprForm source_match_expr_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceMatchExprForm){source_child(ctx, node, 0), source_children(ctx, node) + 1, (int)node->row.count - 1};
}
static SourceMatchArmForm source_match_arm_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceMatchArmForm){source_child(ctx, node, 0), source_child(ctx, node, 1), source_child(ctx, node, 2)};
}

/* ---- Patterns ---- */

static SourcePatternRangeForm source_pattern_range_form(const SourceContext *ctx, const SourceNode *node) {
    return source_range_form(ctx, node);
}
static SourcePatternMultiForm source_pattern_multi_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourcePatternMultiForm){node->row.count ? source_children(ctx, node) : NULL, (int)node->row.count};
}
static SourcePatternTupleForm source_pattern_tuple_form(const SourceContext *ctx, const SourceNode *node) {
    return source_pattern_multi_form(ctx, node);
}
static SourcePatternAdtForm source_pattern_adt_form(const SourceContext *ctx, const SourceNode *node) {
    const struct SourceFieldsForm fields = source_fields_form(ctx, node);
    return (SourcePatternAdtForm){fields.type_path, fields.field_values, fields.field_names, fields.field_name_spans,
        fields.field_count};
}
static SourcePatternArrayForm source_pattern_array_form(const SourceContext *ctx, const SourceNode *node) {
    const bool rest = node->row.flags & XR_HIR_FLAG_REST;
    SourcePatternArrayForm form = {.patterns = node->row.count ? source_children(ctx, node) : NULL,
        .count = (int)node->row.count - rest, .has_rest = rest};
    form.rest_binding = rest ? form.patterns[form.count] : NULL;
    form.rest_name = form.rest_binding ? source_written_name(ctx, form.rest_binding) : NULL;
    return form;
}
static SourcePatternTypeForm source_pattern_type_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourcePatternTypeForm){source_written_type(ctx, node->row.data), source_only(ctx, node)};
}

/* ---- Statements ---- */

static SourceBlockForm source_block_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceBlockForm){node->row.count ? source_children(ctx, node) : NULL, (int)node->row.count};
}
static SourceProgramForm source_program_form(const SourceContext *ctx, const SourceNode *node) {
    return source_block_form(ctx, node);
}
static SourceVarDeclForm source_var_decl_form(const SourceContext *ctx, const SourceNode *node) {
    const XrHirDefinition *name = source_definition(ctx, node);
    return (SourceVarDeclForm){source_tree_text(ctx, name->name), source_only(ctx, node),
        !(name->flags & XR_HIR_DEF_MUTABLE), name->flags & XR_HIR_DEF_BORROWED, source_written_type(ctx, name->type),
        (int)source_item_signature(ctx, node)->attribute_count};
}
static SourceIfStmtForm source_if_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceIfStmtForm){source_child(ctx, node, 0), source_child(ctx, node, 1), source_child(ctx, node, 2)};
}
static SourceWhileStmtForm source_while_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceWhileStmtForm){source_tree_text(ctx, node->row.data), source_child(ctx, node, 0),
        source_child(ctx, node, 1)};
}
/* The block around a counted loop holds what the loop declares first. */
static SourceForStmtForm source_for_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    const SourceNode *loop = node->row.kind == XR_HIR_NODE_BLOCK ? source_child(ctx, node, 1) : node;
    return (SourceForStmtForm){source_tree_text(ctx, loop->row.data), loop == node ? NULL : source_child(ctx, node, 0),
        source_child(ctx, loop, 0), source_child(ctx, loop, 2), source_child(ctx, loop, 1)};
}
static SourceForInStmtForm source_for_in_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    const SourceNode *first = source_child(ctx, node, 0), *second = source_child(ctx, node, 1);
    const uint32_t flags = node->row.flags;
    return (SourceForInStmtForm){.label = source_tree_text(ctx, node->row.data),
        .item_name = first ? source_definition_name(ctx, first) : "_",
        .value_name = second ? source_definition_name(ctx, second) : flags & XR_HIR_FLAG_PAIR ? "_" : NULL,
        .item_span = first ? source_definition_span(ctx, first) : (XrNameSpan){0},
        .value_span = second ? source_definition_span(ctx, second) : (XrNameSpan){0},
        .keyword_span = source_member_span(ctx, node), .is_keyvalue = flags & XR_HIR_FLAG_PAIR,
        .is_tuple_head = flags & XR_HIR_FLAG_TUPLE_HEAD, .is_typed = flags & XR_HIR_FLAG_TYPED,
        .item_type = first ? source_written_type(ctx, source_definition(ctx, first)->type) : NULL,
        .collection = source_child(ctx, node, 2), .body = source_child(ctx, node, 3)};
}
/* The label of the loop that an exit leads to, or the one that names no loop. */
static SourceBreakStmtForm source_break_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    if (node->row.kind == XR_HIR_NODE_POISON) return (SourceBreakStmtForm){source_written_member(ctx, node)};
    return (SourceBreakStmtForm){source_tree_text(ctx, ctx->tree->view.nodes[node->row.data - 1].data)};
}
static SourceReturnStmtForm source_return_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceReturnStmtForm){node->row.count ? source_children(ctx, node) : NULL, (int)node->row.count};
}
static SourceTryCatchForm source_try_catch_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceTryCatchForm){source_only(ctx, node), source_children(ctx, node) + 1, (int)node->row.count - 1};
}
static SourceCatchClauseForm source_catch_clause_form(const SourceContext *ctx, const SourceCatchClause *clause) {
    SourceNode *head = source_child(ctx, clause, 0);
    const bool named = head && head->row.kind == XR_HIR_NODE_BIND;
    const XrNameSpan at = clause->row.flags & XR_HIR_FLAG_MARKED ? source_member_span(ctx, clause) : (XrNameSpan){0};
    return (SourceCatchClauseForm){.type = source_written_type(ctx, clause->row.data), .body = source_child(ctx, clause, 1),
        .forbidden_header = clause->row.flags & XR_HIR_FLAG_FORBIDDEN, .pattern = named ? NULL : head,
        .var_name = named ? source_definition_name(ctx, head) : NULL, .var_line = at.line, .var_column = at.column};
}
static SourceSelectStmtForm source_select_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceSelectStmtForm){node->row.count ? source_children(ctx, node) : NULL, (int)node->row.count};
}
static SourceSelectCaseForm source_select_case_form(const SourceContext *ctx, const SourceNode *node) {
    const SourceNode *name = source_child(ctx, node, 2);
    const XrSelectArmKind kind = (XrSelectArmKind)node->row.data;
    return (SourceSelectCaseForm){name ? source_definition_name(ctx, name) : kind == XR_SELECT_RECV ? "_" : NULL,
        name ? source_definition_span(ctx, name) : (XrNameSpan){0}, source_child(ctx, node, 0), source_child(ctx, node, 1), source_child(ctx, node, 3), kind};
}
static SourceScopeBlockForm source_scope_block_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceScopeBlockForm){source_only(ctx, node), (uint8_t)node->row.data};
}
static SourceProvideBlockForm source_provide_block_form(const SourceContext *ctx, const SourceNode *node) {
    _Static_assert(sizeof(SourceProvideBinding) == 2 * sizeof(SourceNode *), "a binding is a key and a value");
    return (SourceProvideBlockForm){(const SourceProvideBinding *)(const void *)(source_children(ctx, node) + 1),
        (int)(node->row.count - 1) / 2, source_child(ctx, node, 0)};
}
static SourceDestructureDeclForm source_destructure_decl_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceDestructureDeclForm){node->row.kind == XR_HIR_NODE_POISON ? NULL : (SourceDestructure *)node,
        source_only(ctx, node), !(node->row.flags & XR_HIR_FLAG_MUTABLE), source_written_type(ctx, node->row.data)};
}
static SourceDestructureAssignForm source_destructure_assign_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceDestructureAssignForm){node->row.kind == XR_HIR_NODE_POISON ? NULL : (SourceDestructure *)node,
        source_only(ctx, node)};
}
/* An element that takes nothing. */
static const SourceMade source_skipped = {.node = {{.kind = XR_HIR_NODE_ANY, .flags = SOURCE_MADE}}};
static bool source_takes_nothing(const SourceDestructure *part) {
    return part->row.kind == XR_HIR_NODE_ANY;
}
static bool source_takes_name(const SourceDestructure *part) {
    return part->row.kind == XR_HIR_NODE_BIND || part->row.kind == XR_HIR_NODE_ASSIGN;
}
static bool source_takes_array(const SourceDestructure *part) {
    return part->row.kind == XR_HIR_NODE_DESTRUCTURE && part->row.flags & XR_HIR_FLAG_ARRAY_FORM;
}
static bool source_takes_tuple(const SourceDestructure *part) {
    return part->row.kind == XR_HIR_NODE_DESTRUCTURE && !(part->row.flags & XR_HIR_FLAG_ARRAY_FORM);
}
static SourceDestructureForm source_destructure_form(const SourceContext *ctx, const SourceDestructure *part) {
    const SourceSpan at = source_span(ctx, part);
    SourceDestructureForm form = {.line = at.line, .column = at.column, .end_line = at.end_line,
        .end_column = at.end_column};
    if (part->row.kind == XR_HIR_NODE_DESTRUCTURE) {
        form.as.array.elements = source_children(ctx, part) + 1;
        form.as.array.element_count = (int)part->row.count - 1;
    } else if (part->row.kind == XR_HIR_NODE_BIND) {
        const XrHirDefinition *name = source_definition(ctx, part);
        /* The parser keeps no place for a name of an array pattern. */
        form.line = (int)name->range.line;
        form.column = (int)name->range.column;
        form.end_line = (int)name->range.end_line;
        form.end_column = (int)name->range.end_column;
        form.as.identifier.name = source_tree_text(ctx, name->name);
        form.as.identifier.type = source_written_type(ctx, name->type);
    } else if (part->row.kind == XR_HIR_NODE_ASSIGN) {
        form.as.identifier.name = source_written_name(ctx, source_only(ctx, part));
    }
    return form;
}

/* ---- Declarations ---- */

static SourceParameterForm source_parameter_form(const SourceContext *ctx, const SourceParameter *node) {
    const XrHirDefinition *parameter = source_definition(ctx, node);
    const SourceSpan at = source_span(ctx, node);
    return (SourceParameterForm){.name = source_tree_text(ctx, parameter->name), .line = (int)parameter->range.line,
        .column = (int)parameter->range.column, .passing_mode = (XrParamMode)parameter->mode,
        .mode_span = {at.line, at.column}, .type = source_written_type(ctx, parameter->type),
        .default_value = source_child(ctx, node, 0), .pattern = source_child(ctx, node, 1),
        .is_rest = parameter->flags & XR_HIR_DEF_REST};
}
static const XrHirAttribute *source_attributes(const SourceContext *ctx, const XrHirSignature *signature) {
    return signature->attribute_count ? &ctx->tree->view.attributes[signature->first_attribute] : NULL;
}
static const XrHirBorrowOrigin *source_lenders(const SourceContext *ctx, const XrHirSignature *signature) {
    return signature->origin_count ? &ctx->tree->view.origins[signature->first_origin] : NULL;
}
static SourceParameter **source_parameters(const SourceContext *ctx, const SourceNode *node, int *count) {
    *count = node->row.count > 2 ? (int)node->row.count - 2 : 0;
    return *count ? source_children(ctx, node) + 2 : NULL;
}
static uint32_t source_thread_promise(uint32_t definition_flags) {
    return definition_flags & XR_HIR_DEF_MAIN ? XR_XIR_FUNCTION_MAIN :
        definition_flags & XR_HIR_DEF_PINNED ? XR_XIR_FUNCTION_PINNED : 0u;
}
static uint32_t source_guarantees(uint32_t flags) {
    return (flags & XR_HIR_DEF_NO_SUSPEND ? XR_XIR_FUNCTION_NO_SUSPEND : 0u) |
        (flags & XR_HIR_DEF_NO_ALLOC ? XR_XIR_FUNCTION_NO_ALLOC : 0u);
}
static SourceFunctionDeclForm source_function_decl_form(const SourceContext *ctx, const SourceNode *node) {
    if (node->row.kind == XR_HIR_NODE_CLOSURE) node = source_only(ctx, node);
    const XrHirSignature *signature = source_item_signature(ctx, node);
    const uint32_t flags = source_definition(ctx, node)->flags;
    SourceFunctionDeclForm form = {.name = source_definition_name(ctx, node),
        .return_type = source_written_type(ctx, signature->result), .borrow_origins = source_lenders(ctx, signature),
        .borrow_origin_count = (int)signature->origin_count, .body = source_only(ctx, node),
        .is_extern = flags & XR_HIR_DEF_EXTERN, .is_unsafe = flags & XR_HIR_DEF_UNSAFE,
        .guarantees = source_guarantees(flags), .thread = source_thread_promise(flags),
        .native = signature->native ? &ctx->tree->view.attributes[signature->native - 1] : NULL,
        .attributes = source_attributes(ctx, signature), .attr_count = (int)signature->attribute_count,
        .extern_abi = source_tree_text(ctx, signature->extern_abi), .extern_flags = signature->extern_flags,
        .throws_clause = source_throws(ctx, node)};
    form.params = source_parameters(ctx, node, &form.param_count);
    form.type_params = source_written_parameters(ctx, node, &form.type_param_count);
    return form;
}
static SourceMethodDeclForm source_method_decl_form(const SourceContext *ctx, const SourceNode *node) {
    const XrHirSignature *signature = source_item_signature(ctx, node);
    const XrHirDefinition *method = source_definition(ctx, node);
    const XrHirDefinition *receiver = signature->receiver ? &ctx->tree->view.definitions[signature->receiver - 1] : NULL;
    const SourceNode *base = source_child(ctx, node, 1);
    const uint32_t flags = method->flags;
    SourceMethodDeclForm form = {.name = source_definition_name(ctx, node),
        .return_type = source_written_type(ctx, signature->result), .throws_clause = source_throws(ctx, node),
        .borrow_origins = source_lenders(ctx, signature), .borrow_origin_count = (int)signature->origin_count,
        .borrow_origin_syntax = (XrBorrowOriginSyntaxState)signature->origin_syntax, .body = source_only(ctx, node),
        .receiver_mode = receiver ? (XrParamMode)receiver->mode : XR_PARAM_READ,
        .attributes = source_attributes(ctx, signature), .attr_count = (int)signature->attribute_count,
        .is_constructor = method->kind == XR_HIR_DEF_CONSTRUCTOR, .is_override = flags & XR_HIR_DEF_OVERRIDE,
        .is_static = flags & XR_HIR_DEF_STATIC, .is_private = flags & XR_HIR_DEF_PRIVATE,
        .is_protected = flags & XR_HIR_DEF_PROTECTED, .is_getter = flags & XR_HIR_DEF_GETTER,
        .is_setter = flags & XR_HIR_DEF_SETTER, .is_static_constructor = flags & XR_HIR_DEF_TYPE_INIT,
        .is_unsafe = flags & XR_HIR_DEF_UNSAFE,
        .guarantees = source_guarantees(flags), .may_suspend = flags & XR_HIR_DEF_SUSPENDS,
        .thread = source_thread_promise(flags)};
    if (receiver) form.receiver_mode_span = (XrNameSpan){(int)receiver->range.line, (int)receiver->range.column};
    form.params = source_parameters(ctx, node, &form.param_count);
    form.is_variadic = form.param_count &&
        source_definition(ctx, form.params[form.param_count - 1])->flags & XR_HIR_DEF_REST;
    form.type_params = source_written_parameters(ctx, node, &form.type_param_count);
    form.conditions = source_type_list(ctx, signature->conditions, &form.condition_count);
    if (base) {
        const SourceArgumentRows rows = source_argument_rows(ctx, base);
        form.base_args = rows.values;
        form.base_arg_count = rows.count;
    }
    return form;
}
static SourceInterfaceMethodForm source_interface_method_form(const SourceContext *ctx, const SourceNode *node) {
    return source_method_decl_form(ctx, node);
}
/* The members of a type stand in two runs; `leading` is the length of the first. */
static void source_member_runs(const SourceContext *ctx, const SourceNode *node, SourceNode ***first, int *first_count,
    SourceNode ***second, int *second_count) {
    const uint32_t leading = source_item_signature(ctx, node)->leading;
    SourceNode **members = node->row.count ? source_children(ctx, node) : NULL;
    *first_count = (int)leading;
    *second_count = (int)(node->row.count - leading);
    *first = leading ? members : NULL;
    *second = node->row.count > leading ? members + leading : NULL;
}
static SourceClassDeclForm source_class_decl_form(const SourceContext *ctx, const SourceNode *node) {
    const XrHirSignature *signature = source_item_signature(ctx, node);
    const uint32_t flags = source_definition(ctx, node)->flags;
    SourceClassDeclForm form = {.name = source_definition_name(ctx, node), .is_open = flags & XR_HIR_DEF_OPEN,
        .is_packed = flags & XR_HIR_DEF_PACKED, .explicit_align = signature->alignment,
        .attributes = source_attributes(ctx, signature), .attr_count = (int)signature->attribute_count};
    if (signature->base) {
        const XrHirTypeSyntax *base = &ctx->tree->view.types[signature->base - 1];
        form.super_module = source_tree_text(ctx, base->qualifier);
        form.super_name = source_tree_text(ctx, base->name);
        if (form.super_module) form.super_name += strlen(form.super_module) + 1;
    }
    form.interfaces = source_type_list(ctx, signature->interfaces, &form.interface_count);
    form.type_params = source_written_parameters(ctx, node, &form.type_param_count);
    source_member_runs(ctx, node, &form.fields, &form.field_count, &form.methods, &form.method_count);
    return form;
}
static SourceInterfaceDeclForm source_interface_decl_form(const SourceContext *ctx, const SourceNode *node) {
    SourceInterfaceDeclForm form = {.name = source_definition_name(ctx, node)};
    form.extends = source_type_list(ctx, source_item_signature(ctx, node)->interfaces, &form.extends_count);
    form.type_params = source_written_parameters(ctx, node, &form.type_param_count);
    form.method_count = (int)node->row.count;
    form.methods = form.method_count ? source_children(ctx, node) : NULL;
    return form;
}
static SourceEnumDeclForm source_enum_decl_form(const SourceContext *ctx, const SourceNode *node) {
    const XrHirSignature *signature = source_item_signature(ctx, node);
    SourceEnumDeclForm form = {.name = source_definition_name(ctx, node), .attr_count = (int)signature->attribute_count};
    form.interfaces = source_type_list(ctx, signature->interfaces, &form.interface_count);
    form.type_params = source_written_parameters(ctx, node, &form.type_param_count);
    source_member_runs(ctx, node, &form.members, &form.member_count, &form.methods, &form.method_count);
    return form;
}
static SourceFieldDeclForm source_field_decl_form(const SourceContext *ctx, const SourceNode *node) {
    const XrHirDefinition *field = source_definition(ctx, node);
    const uint32_t flags = field->flags;
    return (SourceFieldDeclForm){.name = source_tree_text(ctx, field->name),
        .field_type = source_written_type(ctx, field->type), .is_private = flags & XR_HIR_DEF_PRIVATE,
        .is_protected = flags & XR_HIR_DEF_PROTECTED, .is_static = flags & XR_HIR_DEF_STATIC,
        .is_const = !(flags & XR_HIR_DEF_MUTABLE),
        .is_flexible = flags & XR_HIR_DEF_FLEXIBLE, .is_unsafe = flags & XR_HIR_DEF_UNSAFE,
        .initializer = source_only(ctx, node)};
}
static SourceEnumMemberForm source_enum_member_form(const SourceContext *ctx, const SourceNode *node) {
    const XrHirDefinition *variant = source_definition(ctx, node);
    return (SourceEnumMemberForm){source_tree_text(ctx, variant->name),
        variant->first ? &ctx->tree->view.definitions[variant->first - 1] : NULL,
        variant->first ? (int)(variant->last - variant->first) + 1 : 0};
}
static SourceTypeAliasForm source_type_alias_form(const SourceContext *ctx, const SourceNode *node) {
    SourceTypeAliasForm form = {.name = source_definition_name(ctx, node),
        .resolved_type = source_written_type(ctx, source_definition(ctx, node)->type)};
    form.type_params = source_written_parameters(ctx, node, &form.type_param_count);
    return form;
}
static SourceImportStmtForm source_import_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    const XrHirImport *row = &ctx->tree->view.imports[node->row.data - 1];
    const XrHirDefinition *whole = &ctx->tree->view.definitions[row->first_definition - 1];
    const XrNameSpan at = {(int)whole->range.line, (int)whole->range.column};
    const bool renamed = whole->flags & XR_HIR_DEF_RENAMED;
    SourceImportStmtForm form = {.module_name = source_tree_text(ctx, row->specifier), .row = row,
        .member_count = (int)row->member_count, .specifier_end = {(int)row->end_line, (int)row->end_column}};
    if (!row->member_count) {
        form.alias = source_tree_text(ctx, whole->name);
        if (renamed) form.alias_span = at;
        else form.module_name_span = at;
    }
    return form;
}
static SourceExportStmtForm source_export_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    const XrHirImport *row = &ctx->tree->view.imports[node->row.data - 1];
    return (SourceExportStmtForm){source_tree_text(ctx, row->specifier), row, (int)row->member_count, row->whole};
}
/* One selected name of an import or an export. */
static SourceImportMember source_import_member(const SourceContext *ctx, const XrHirImport *row, int index) {
    const XrHirDefinition *local = &ctx->tree->view.definitions[row->first_definition - 1 + (uint32_t)index];
    const uint32_t member = row->first_member - 1 + (uint32_t)index;
    SourceImportMember form = {.name = ctx->tree->names[member], .name_span = ctx->tree->name_spans[member],
        .gone = local->flags & XR_HIR_DEF_GONE};
    if (local->flags & XR_HIR_DEF_RENAMED) {
        form.alias = source_tree_text(ctx, local->name);
        form.alias_span = (XrNameSpan){(int)local->range.line, (int)local->range.column};
    }
    return form;
}
