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
    static const XrHirDefinition none;
    const SourceMade *made = source_made(node);
    if (made && made->definition) return made->definition;
    return node->row.data && node->row.kind != XR_HIR_NODE_POISON ? &ctx->tree->view.definitions[node->row.data - 1] : &none;
}
static const char *source_definition_name(const SourceContext *ctx, const SourceNode *node) {
    const SourceMade *made = source_made(node);
    return made && made->name ? made->name : source_tree_text(ctx, source_definition(ctx, node)->name);
}
static const XrHirSignature *source_item_signature(const SourceContext *ctx, const SourceNode *node) {
    static const XrHirSignature none;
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
static uint32_t source_origin(const SourceContext *ctx, const SourceNode *node) {
    (void)ctx;
    return node->row.origin;
}

/* ---- Kinds ---- */

/* A link of an optional chain either binds its object or follows a link that does. */
static bool source_is_link(const SourceContext *ctx, const SourceNode *node) {
    const SourceNode *object = source_child(ctx, node, 0);
    return node->row.flags & XR_HIR_FLAG_IMPLICIT_LINK || (object && object->row.kind == XR_HIR_NODE_OPTIONAL_BIND);
}
static AstNodeType source_operator_form(uint32_t op) {
    static const uint8_t forms[XR_HIR_OPERATOR_COUNT] = {
        [XR_HIR_ADD] = AST_BINARY_ADD, [XR_HIR_SUBTRACT] = AST_BINARY_SUB, [XR_HIR_MULTIPLY] = AST_BINARY_MUL,
        [XR_HIR_DIVIDE] = AST_BINARY_DIV, [XR_HIR_REMAINDER] = AST_BINARY_MOD, [XR_HIR_BIT_AND] = AST_BINARY_BAND,
        [XR_HIR_BIT_OR] = AST_BINARY_BOR, [XR_HIR_BIT_XOR] = AST_BINARY_BXOR, [XR_HIR_SHIFT_LEFT] = AST_BINARY_LSHIFT,
        [XR_HIR_SHIFT_RIGHT] = AST_BINARY_RSHIFT, [XR_HIR_EQUAL] = AST_BINARY_EQ, [XR_HIR_UNEQUAL] = AST_BINARY_NE,
        [XR_HIR_LESS] = AST_BINARY_LT, [XR_HIR_LESS_EQUAL] = AST_BINARY_LE, [XR_HIR_GREATER] = AST_BINARY_GT,
        [XR_HIR_GREATER_EQUAL] = AST_BINARY_GE, [XR_HIR_AND] = AST_BINARY_AND, [XR_HIR_OR] = AST_BINARY_OR,
        [XR_HIR_NEGATE] = AST_UNARY_NEG, [XR_HIR_NOT] = AST_UNARY_NOT, [XR_HIR_COMPLEMENT] = AST_UNARY_BNOT};
    return (AstNodeType)forms[op];
}
static AstNodeType source_call_kind(const SourceContext *ctx, const SourceNode *node) {
    const SourceNode *callee = source_child(ctx, node, 0);
    if (callee && callee->row.kind == XR_HIR_NODE_SUPER) return AST_SUPER_CALL;
    return callee && callee->row.kind == XR_HIR_NODE_TYPE_NAME && callee->row.flags & XR_HIR_FLAG_SYNTHESIZED ?
        AST_NEW_EXPR : AST_CALL_EXPR;
}
static AstNodeType source_item_form(const SourceContext *ctx, const SourceNode *node) {
    const XrHirDefinition *item = source_definition(ctx, node);
    switch (item->kind) {
    case XR_HIR_DEF_METHOD: case XR_HIR_DEF_CONSTRUCTOR:
        return item->parent && ctx->tree->view.definitions[item->parent - 1].kind == XR_HIR_DEF_INTERFACE ?
            AST_INTERFACE_METHOD : AST_METHOD_DECL;
    case XR_HIR_DEF_CLASS: return AST_CLASS_DECL;
    case XR_HIR_DEF_STRUCT: return AST_STRUCT_DECL;
    case XR_HIR_DEF_UNION: return AST_UNION_DECL;
    case XR_HIR_DEF_ENUM: return AST_ENUM_DECL;
    case XR_HIR_DEF_INTERFACE: return AST_INTERFACE_DECL;
    case XR_HIR_DEF_ALIAS: return AST_TYPE_ALIAS;
    case XR_HIR_DEF_FIELD: return AST_FIELD_DECL;
    case XR_HIR_DEF_VARIANT: return AST_ENUM_MEMBER;
    case XR_HIR_DEF_PROPERTY: return AST_INTERFACE_PROPERTY;
    default: return AST_FUNCTION_DECL;
    }
}
static AstNodeType source_place_form(const SourceContext *ctx, const SourceNode *node) {
    const SourceNode *place = source_child(ctx, node, 0);
    uint32_t kind = place ? source_kind(place) : XR_HIR_NODE_REFERENCE;
    if (kind == XR_HIR_NODE_INDEX) return AST_INDEX_SET;
    return kind == XR_HIR_NODE_REFERENCE && !place->row.count ? AST_ASSIGNMENT : AST_MEMBER_SET;
}
static AstNodeType source_form(const SourceContext *ctx, const SourceNode *node) {
    const uint32_t flags = node->row.flags, data = node->row.data;
    switch ((XrHirNodeKind)source_kind(node)) {
    case XR_HIR_NODE_NULL: return AST_LITERAL_NULL;
    case XR_HIR_NODE_BOOL: return data ? AST_LITERAL_TRUE : AST_LITERAL_FALSE;
    case XR_HIR_NODE_INT: return AST_LITERAL_INT;
    case XR_HIR_NODE_FLOAT: return AST_LITERAL_FLOAT;
    case XR_HIR_NODE_BIGINT: return AST_LITERAL_BIGINT;
    case XR_HIR_NODE_RUNE: return AST_LITERAL_RUNE;
    case XR_HIR_NODE_STRING: return AST_LITERAL_STRING;
    case XR_HIR_NODE_REGEX: return AST_LITERAL_REGEX;
    case XR_HIR_NODE_BYTES: return AST_FIXED_BYTES_LITERAL;
    case XR_HIR_NODE_CONCAT: return AST_TEMPLATE_STRING;
    case XR_HIR_NODE_BINARY: case XR_HIR_NODE_LOGICAL: case XR_HIR_NODE_UNARY: return source_operator_form(data);
    case XR_HIR_NODE_CONDITIONAL: return AST_TERNARY;
    case XR_HIR_NODE_OPTIONAL_SCOPE:
        return source_kind(source_child(ctx, node, 0)) == XR_HIR_NODE_CALL ? AST_CALL_EXPR : AST_OPTIONAL_CHAIN;
    case XR_HIR_NODE_OPTIONAL_BIND: return AST_OPTIONAL_CHAIN;
    case XR_HIR_NODE_OPTIONAL_ELSE: return AST_NULLISH_COALESCE;
    case XR_HIR_NODE_OPTIONAL_FORCE: return AST_FORCE_UNWRAP;
    case XR_HIR_NODE_CAST: return AST_AS_EXPR;
    case XR_HIR_NODE_TYPE_TEST: return AST_IS_EXPR;
    case XR_HIR_NODE_COMPTIME: return AST_COMPTIME_EXPR;
    case XR_HIR_NODE_RANGE: return AST_RANGE;
    case XR_HIR_NODE_REFERENCE:
        if (!node->row.count) return AST_VARIABLE;
        return source_is_link(ctx, node) ? AST_OPTIONAL_CHAIN : AST_MEMBER_ACCESS;
    case XR_HIR_NODE_TYPE_NAME: return AST_NEW_EXPR;
    case XR_HIR_NODE_SPECIALIZE: return AST_FUNCTION_REF;
    case XR_HIR_NODE_THIS: return AST_THIS_EXPR;
    case XR_HIR_NODE_SUPER: return AST_SUPER_CALL;
    case XR_HIR_NODE_FIELD: return source_is_link(ctx, node) ? AST_OPTIONAL_CHAIN : AST_MEMBER_ACCESS;
    case XR_HIR_NODE_INDEX: return source_is_link(ctx, node) ? AST_OPTIONAL_CHAIN : AST_INDEX_GET;
    case XR_HIR_NODE_SLICE: return AST_SLICE_EXPR;
    case XR_HIR_NODE_CALL: return source_call_kind(ctx, node);
    case XR_HIR_NODE_CLOSURE: return AST_FUNCTION_EXPR;
    case XR_HIR_NODE_ARRAY: case XR_HIR_NODE_ARRAY_REPEAT: return AST_ARRAY_LITERAL;
    case XR_HIR_NODE_TUPLE: return AST_TUPLE_LITERAL;
    case XR_HIR_NODE_MAP: return AST_MAP_LITERAL;
    case XR_HIR_NODE_SPREAD: return AST_SPREAD_EXPR;
    case XR_HIR_NODE_AGGREGATE: return AST_STRUCT_LITERAL;
    case XR_HIR_NODE_VARIANT: return AST_ENUM_CONSTRUCT;
    case XR_HIR_NODE_ASSIGN: return source_place_form(ctx, node);
    case XR_HIR_NODE_UPDATE:
        if (!(flags & XR_HIR_FLAG_STEP)) return AST_COMPOUND_ASSIGNMENT;
        return source_child(ctx, node, 1)->row.data == XR_HIR_ADD ? AST_INC : AST_DEC;
    case XR_HIR_NODE_MATCH: return AST_MATCH_EXPR;
    case XR_HIR_NODE_GO: return AST_GO_EXPR;
    case XR_HIR_NODE_AWAIT: return AST_AWAIT_EXPR;
    case XR_HIR_NODE_CHANNEL: return AST_CHANNEL_NEW;
    case XR_HIR_NODE_CANCELLED: return AST_CANCELLED_EXPR;
    case XR_HIR_NODE_MOVE: return AST_MOVE_EXPR;
    case XR_HIR_NODE_COPY: return AST_COPY_EXPR;
    case XR_HIR_NODE_UNSAFE: return AST_UNSAFE_EXPR;
    case XR_HIR_NODE_TRY: return AST_TRY_EXPR;
    case XR_HIR_NODE_BLOCK: return flags & XR_HIR_FLAG_COUNTED ? AST_FOR_STMT : AST_BLOCK;
    case XR_HIR_NODE_EVALUATE: return AST_EXPR_STMT;
    case XR_HIR_NODE_BIND:
        return source_definition(ctx, node)->flags & XR_HIR_DEF_MUTABLE ? AST_VAR_DECL : AST_CONST_DECL;
    case XR_HIR_NODE_DESTRUCTURE:
        return flags & XR_HIR_FLAG_DECLARES ? AST_DESTRUCTURE_DECL : AST_DESTRUCTURE_ASSIGN;
    case XR_HIR_NODE_IF: return AST_IF_STMT;
    case XR_HIR_NODE_LOOP: return flags & XR_HIR_FLAG_COUNTED ? AST_FOR_STMT : AST_WHILE_STMT;
    case XR_HIR_NODE_FOR_IN: return AST_FOR_IN_STMT;
    case XR_HIR_NODE_BREAK: return AST_BREAK_STMT;
    case XR_HIR_NODE_CONTINUE: return AST_CONTINUE_STMT;
    case XR_HIR_NODE_RETURN: return AST_RETURN_STMT;
    case XR_HIR_NODE_THROW: return AST_THROW_STMT;
    case XR_HIR_NODE_YIELD: return AST_YIELD_STMT;
    case XR_HIR_NODE_DEFER: return AST_DEFER_STMT;
    case XR_HIR_NODE_HANDLE: return AST_TRY_CATCH;
    case XR_HIR_NODE_SELECT: return AST_SELECT_STMT;
    case XR_HIR_NODE_SELECT_ARM: return AST_SELECT_CASE;
    case XR_HIR_NODE_TASK_SCOPE: return AST_SCOPE_BLOCK;
    case XR_HIR_NODE_PROVIDE: return AST_PROVIDE_BLOCK;
    case XR_HIR_NODE_ARM: return AST_MATCH_ARM;
    case XR_HIR_NODE_ANY: return AST_PATTERN_WILDCARD;
    case XR_HIR_NODE_NAME: return AST_VARIABLE;
    case XR_HIR_NODE_VALUE: return AST_PATTERN_LITERAL;
    case XR_HIR_NODE_INTERVAL: return AST_PATTERN_RANGE;
    case XR_HIR_NODE_ALTERNATIVES: return AST_PATTERN_MULTI;
    case XR_HIR_NODE_TUPLE_SHAPE: return AST_PATTERN_TUPLE;
    case XR_HIR_NODE_ARRAY_SHAPE: return AST_PATTERN_ARRAY;
    case XR_HIR_NODE_VARIANT_SHAPE: return flags & XR_HIR_FLAG_PATH ? AST_PATTERN_LITERAL : AST_PATTERN_ADT;
    case XR_HIR_NODE_TYPE_SHAPE: return AST_PATTERN_TYPE;
    case XR_HIR_NODE_MODULE: return AST_PROGRAM;
    case XR_HIR_NODE_FUNCTION: case XR_HIR_NODE_TYPE: case XR_HIR_NODE_MEMBER: return source_item_form(ctx, node);
    case XR_HIR_NODE_IMPORT: return AST_IMPORT_STMT;
    case XR_HIR_NODE_EXPORT: return AST_EXPORT_STMT;
    case XR_HIR_NODE_ASSEMBLY: return AST_GLOBAL_ASM;
    default: return AST_ENUM_INDEX; /* a shape that no program has */
    }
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

static uint8_t source_type_kind(const SourceTypeRef *type) {
    switch ((XrHirSyntaxKind)type->row.kind) {
    case XR_HIR_SYNTAX_SCALAR: return XR_TREF_SCALAR;
    case XR_HIR_SYNTAX_STRING: return XR_TREF_STRING;
    case XR_HIR_SYNTAX_BOOL: return XR_TREF_BOOL;
    case XR_HIR_SYNTAX_RUNE: return XR_TREF_RUNE;
    case XR_HIR_SYNTAX_UNIT: return XR_TREF_UNIT;
    case XR_HIR_SYNTAX_NULL: return XR_TREF_NULL;
    case XR_HIR_SYNTAX_NAMED: return type->row.count ? XR_TREF_GENERIC : XR_TREF_NAMED;
    case XR_HIR_SYNTAX_OPTIONAL: return XR_TREF_OPTIONAL;
    case XR_HIR_SYNTAX_UNION: return XR_TREF_UNION;
    case XR_HIR_SYNTAX_FUNCTION: return XR_TREF_FUNCTION;
    case XR_HIR_SYNTAX_TUPLE: return XR_TREF_TUPLE;
    case XR_HIR_SYNTAX_FIXED_ARRAY: return XR_TREF_FIXED_ARRAY;
    default: return XR_TREF_ERROR;
    }
}
static bool source_names_parameter(const SourceContext *ctx, const SourceTypeRef *type) {
    return type->row.target && ctx->tree->view.definitions[type->row.target - 1].kind == XR_HIR_DEF_TYPE_PARAMETER;
}
static SourceTypeRefForm source_type_ref_form(const SourceContext *ctx, const SourceTypeRef *type) {
    const XrHirTypeSyntax *row = &type->row;
    const bool made = row->flags & SOURCE_MADE, callable = row->kind == XR_HIR_SYNTAX_FUNCTION;
    SourceTypeRefForm form = {.kind = source_type_kind(type), .line = (int)row->line, .column = (int)row->column,
        .nchildren = (int)row->count - callable, .children = row->count ? source_type_children(ctx, type) : NULL,
        .name = made ? ((const SourceMadeType *)type)->name : source_tree_text(ctx, row->name),
        .parameter_escaping = row->flags & XR_HIR_SYNTAX_ESCAPING,
        .function_rest = row->flags & XR_HIR_SYNTAX_REST_LAST,
        .requires_nosuspend = row->flags & XR_HIR_SYNTAX_NO_SUSPEND, .lends = row->flags & XR_HIR_SYNTAX_LENDS,
        .throws_clause = {.syntax = (XrThrowsSyntax)row->throws_syntax, .line = (int)row->throws_line,
            .column = (int)row->throws_column},
        .fixed_length_expr = row->length ? (SourceNode *)&ctx->tree->view.nodes[row->length - 1] : NULL};
    if (row->range.end_line)
        form.name_span = (XrTypeNameSpan){(int)row->range.line, (int)row->range.column,
            (int)(row->range.end_column - row->range.column)};
    if (callable) {
        form.callable_root = (XrCallableRootSyntax)row->detail;
        form.throws_clause.type = form.children[form.nchildren];
        form.function_params = &ctx->tree->view.arguments[row->first_parameter];
    } else if (row->kind == XR_HIR_SYNTAX_SCALAR) {
        form.scalar_rep = (uint8_t)row->detail;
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
    return (SourceThrowsClause){(XrThrowsSyntax)signature->throws_syntax,
        source_written_type(ctx, signature->throws_type), (int)signature->throws_line, (int)signature->throws_column};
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
    case XR_HIR_NODE_BIGINT: form.raw_value.bigint_val = text; break;
    case XR_HIR_NODE_RUNE: form.raw_value.rune_val = (uint32_t)value->bits; break;
    case XR_HIR_NODE_REGEX:
        form.raw_value.regex.pattern = text;
        form.raw_value.regex.flags = source_tree_text(ctx, value->extra);
        break;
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
static SourceUnaryForm source_unary_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceUnaryForm){source_only(ctx, node)};
}
static SourceNode *source_grouping_form(const SourceContext *ctx, const SourceNode *node) {
    return source_only(ctx, node);
}
static SourceNode *source_expr_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    return source_only(ctx, node);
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
static SourceOptionalChainForm source_optional_chain_form(const SourceContext *ctx, const SourceNode *node) {
    if (node->row.kind == XR_HIR_NODE_OPTIONAL_SCOPE) node = source_only(ctx, node);
    if (node->row.kind == XR_HIR_NODE_OPTIONAL_BIND)
        return (SourceOptionalChainForm){.object = source_only(ctx, node), .chain_type = 3};
    SourceNode *object = source_only(ctx, node);
    const bool binds = object && object->row.kind == XR_HIR_NODE_OPTIONAL_BIND, index = source_kind(node) == XR_HIR_NODE_INDEX;
    return (SourceOptionalChainForm){.object = binds ? source_only(ctx, object) : object, .implicit_link = !binds,
        .index = index ? source_child(ctx, node, 1) : NULL, .chain_type = index,
        .name = index ? NULL : source_written_member(ctx, node)};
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
    XrCallArgLabel *labels;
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
    if (node->row.kind == XR_HIR_NODE_OPTIONAL_SCOPE) node = source_only(ctx, node);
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
static SourceComptimeExprForm source_comptime_expr_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceComptimeExprForm){source_only(ctx, node)};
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
static SourceSpreadExprForm source_spread_expr_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceSpreadExprForm){source_only(ctx, node)};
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
static SourceIndexSetForm source_index_set_form(const SourceContext *ctx, const SourceNode *node) {
    const SourceNode *place = source_child(ctx, node, 0);
    return (SourceIndexSetForm){source_child(ctx, place, 0), source_child(ctx, place, 1), source_child(ctx, node, 1)};
}
static XrTokenType source_compound_token(uint32_t op) {
    static const uint16_t tokens[] = {[XR_HIR_ADD] = TK_PLUS_ASSIGN, [XR_HIR_SUBTRACT] = TK_MINUS_ASSIGN,
        [XR_HIR_MULTIPLY] = TK_MUL_ASSIGN, [XR_HIR_DIVIDE] = TK_DIV_ASSIGN, [XR_HIR_REMAINDER] = TK_MOD_ASSIGN,
        [XR_HIR_BIT_AND] = TK_AND_ASSIGN, [XR_HIR_BIT_OR] = TK_OR_ASSIGN, [XR_HIR_BIT_XOR] = TK_XOR_ASSIGN,
        [XR_HIR_SHIFT_LEFT] = TK_LSHIFT_ASSIGN, [XR_HIR_SHIFT_RIGHT] = TK_RSHIFT_ASSIGN};
    return (XrTokenType)tokens[op];
}
static SourceCompoundAssignmentForm source_compound_assignment_form(const SourceContext *ctx, const SourceNode *node) {
    if (node->row.kind == XR_HIR_NODE_POISON) return (SourceCompoundAssignmentForm){0};
    const SourceNode *place = source_child(ctx, node, 0), *combined = source_child(ctx, node, 1);
    SourceCompoundAssignmentForm form = {.op = source_compound_token(combined->row.data),
        .value = source_child(ctx, combined, 1), .object = source_only(ctx, place)};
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
static SourceTernaryForm source_ternary_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceTernaryForm){source_child(ctx, node, 0), source_child(ctx, node, 1), source_child(ctx, node, 2)};
}
static SourceRangeForm source_range_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceRangeForm){source_child(ctx, node, 0), source_child(ctx, node, 1),
        node->row.flags & XR_HIR_FLAG_INCLUSIVE};
}
static SourceMoveExprForm source_move_expr_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceMoveExprForm){source_only(ctx, node)};
}
static SourceUnsafeExprForm source_unsafe_expr_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceUnsafeExprForm){source_only(ctx, node)};
}
static SourceTryExprForm source_try_expr_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceTryExprForm){source_only(ctx, node),
        node->row.flags & XR_HIR_FLAG_ASSERT ? XR_TRY_ASSERT : XR_TRY_OPTIONAL};
}
static SourceGoExprForm source_go_expr_form(const SourceContext *ctx, const SourceNode *node) {
    const uint32_t flags = node->row.flags;
    return (SourceGoExprForm){.expr = source_only(ctx, node), .name = source_tree_text(ctx, node->row.data),
        .link_mode = flags & XR_HIR_FLAG_LINKED ? XR_LINK_LINKED : XR_LINK_NONE,
        .spawn_kind = flags & XR_HIR_FLAG_THREAD ? XR_SPAWN_THREAD : XR_SPAWN_COROUTINE,
        .explicit_discard = flags & XR_HIR_FLAG_DISCARD, .main_domain = flags & XR_HIR_FLAG_MAIN,
        .background = flags & XR_HIR_FLAG_BACKGROUND, .pinned = flags & XR_HIR_FLAG_PINNED};
}
static SourceAwaitExprForm source_await_expr_form(const SourceContext *ctx, const SourceNode *node) {
    const uint32_t flags = node->row.flags;
    return (SourceAwaitExprForm){.expr = source_child(ctx, node, 0), .timeout = source_child(ctx, node, 1),
        .into = source_child(ctx, node, 2), .is_any = flags & XR_HIR_FLAG_ANY, .is_all = flags & XR_HIR_FLAG_ALL,
        .is_any_success = flags & XR_HIR_FLAG_ANY_SUCCESS};
}
static SourceChannelNewForm source_channel_new_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceChannelNewForm){source_only(ctx, node)};
}
static SourceMatchExprForm source_match_expr_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceMatchExprForm){source_child(ctx, node, 0), source_children(ctx, node) + 1, (int)node->row.count - 1};
}
static SourceMatchArmForm source_match_arm_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceMatchArmForm){source_child(ctx, node, 0), source_child(ctx, node, 1), source_child(ctx, node, 2)};
}

/* ---- Patterns ---- */

static SourcePatternLiteralForm source_pattern_literal_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourcePatternLiteralForm){source_only(ctx, node)};
}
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
    const SourceNode *name = source_only(ctx, node);
    return (SourcePatternTypeForm){source_written_type(ctx, node->row.data), name ? source_written_name(ctx, name) : NULL};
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
        !(name->flags & XR_HIR_DEF_MUTABLE), source_written_type(ctx, name->type),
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
static SourceContinueStmtForm source_continue_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    return source_break_stmt_form(ctx, node);
}
static SourceReturnStmtForm source_return_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceReturnStmtForm){node->row.count ? source_children(ctx, node) : NULL, (int)node->row.count};
}
static SourceThrowStmtForm source_throw_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceThrowStmtForm){source_only(ctx, node)};
}
static SourceYieldStmtForm source_yield_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceYieldStmtForm){source_only(ctx, node)};
}
static SourceDeferStmtForm source_defer_stmt_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceDeferStmtForm){source_only(ctx, node)};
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
        source_child(ctx, node, 0), source_child(ctx, node, 1), source_child(ctx, node, 3), kind};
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
        source_only(ctx, node), !(node->row.flags & XR_HIR_FLAG_MUTABLE)};
}
static SourceDestructureAssignForm source_destructure_assign_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceDestructureAssignForm){node->row.kind == XR_HIR_NODE_POISON ? NULL : (SourceDestructure *)node,
        source_only(ctx, node)};
}
/* An element that takes nothing. */
static const SourceMade source_skipped = {.node = {{.kind = XR_HIR_NODE_ANY, .flags = SOURCE_MADE}}};
static SourceDestructureForm source_destructure_form(const SourceContext *ctx, const SourceDestructure *part) {
    const SourceSpan at = source_span(ctx, part);
    SourceDestructureForm form = {.type = PATTERN_SKIP, .line = at.line, .column = at.column, .end_line = at.end_line,
        .end_column = at.end_column};
    if (part->row.kind == XR_HIR_NODE_DESTRUCTURE) {
        form.type = part->row.flags & XR_HIR_FLAG_ARRAY_FORM ? PATTERN_ARRAY : PATTERN_TUPLE;
        form.as.array.elements = source_children(ctx, part) + 1;
        form.as.array.element_count = (int)part->row.count - 1;
    } else if (part->row.kind == XR_HIR_NODE_BIND) {
        const XrHirDefinition *name = source_definition(ctx, part);
        form.type = PATTERN_IDENTIFIER;
        /* The parser keeps no place for a name of an array pattern. */
        form.line = (int)name->range.line;
        form.column = (int)name->range.column;
        form.end_line = (int)name->range.end_line;
        form.end_column = (int)name->range.end_column;
        form.as.identifier.name = source_tree_text(ctx, name->name);
        form.as.identifier.type = source_written_type(ctx, name->type);
    } else if (part->row.kind == XR_HIR_NODE_ASSIGN) {
        form.type = PATTERN_IDENTIFIER;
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
static SourceFunctionDeclForm source_function_decl_form(const SourceContext *ctx, const SourceNode *node) {
    if (node->row.kind == XR_HIR_NODE_CLOSURE) node = source_only(ctx, node);
    const XrHirSignature *signature = source_item_signature(ctx, node);
    const uint32_t flags = source_definition(ctx, node)->flags;
    SourceFunctionDeclForm form = {.name = source_definition_name(ctx, node),
        .return_type = source_written_type(ctx, signature->result), .borrow_origins = source_lenders(ctx, signature),
        .borrow_origin_count = (int)signature->origin_count, .body = source_only(ctx, node),
        .is_extern = flags & XR_HIR_DEF_EXTERN, .is_unsafe = flags & XR_HIR_DEF_UNSAFE,
        .is_nosuspend = flags & XR_HIR_DEF_NO_SUSPEND,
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
        .op_type = (OperatorType)signature->operator_kind, .attr_count = (int)signature->attribute_count,
        .is_constructor = method->kind == XR_HIR_DEF_CONSTRUCTOR, .is_override = flags & XR_HIR_DEF_OVERRIDE,
        .is_static = flags & XR_HIR_DEF_STATIC, .is_private = flags & XR_HIR_DEF_PRIVATE,
        .is_protected = flags & XR_HIR_DEF_PROTECTED, .is_getter = flags & XR_HIR_DEF_GETTER,
        .is_setter = flags & XR_HIR_DEF_SETTER, .is_static_constructor = flags & XR_HIR_DEF_TYPE_INIT,
        .is_operator = flags & XR_HIR_DEF_OPERATOR, .is_unsafe = flags & XR_HIR_DEF_UNSAFE,
        .is_nosuspend = flags & XR_HIR_DEF_NO_SUSPEND};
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
    SourceClassDeclForm form = {.name = source_definition_name(ctx, node), .explicit_final = flags & XR_HIR_DEF_FINAL,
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
    source_member_runs(ctx, node, &form.methods, &form.method_count, &form.properties, &form.property_count);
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
static SourceInterfacePropertyForm source_interface_property_form(const SourceContext *ctx, const SourceNode *node) {
    return (SourceInterfacePropertyForm){source_written_type(ctx, source_definition(ctx, node)->type)};
}
static SourceFieldDeclForm source_field_decl_form(const SourceContext *ctx, const SourceNode *node) {
    const XrHirDefinition *field = source_definition(ctx, node);
    const uint32_t flags = field->flags;
    return (SourceFieldDeclForm){.name = source_tree_text(ctx, field->name),
        .field_type = source_written_type(ctx, field->type), .is_private = flags & XR_HIR_DEF_PRIVATE,
        .is_protected = flags & XR_HIR_DEF_PROTECTED, .is_static = flags & XR_HIR_DEF_STATIC,
        .is_final = flags & XR_HIR_DEF_FINAL, .is_const = !(flags & XR_HIR_DEF_MUTABLE),
        .is_flexible = flags & XR_HIR_DEF_FLEXIBLE, .is_weak = flags & XR_HIR_DEF_WEAK,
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
    SourceImportMember form = {.name = ctx->tree->names[member], .name_span = ctx->tree->name_spans[member]};
    if (local->flags & XR_HIR_DEF_RENAMED) {
        form.alias = source_tree_text(ctx, local->name);
        form.alias_span = (XrNameSpan){(int)local->range.line, (int)local->range.column};
    }
    return form;
}
