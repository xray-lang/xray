/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_expression.inc.c - Expressions
 *
 * KEY CONCEPT:
 *   A shorthand is written out so that each part is evaluated once and in the
 *   order the source gives. HELD stands for a value its named node evaluated.
 */
static XrHirId literal_node(HirBuilder *b, XrHirNodeKind kind, const AstNode *syntax, XrHirLiteralValue value) {
    XrHirId node = open_node(b, kind, syntax);
    XrHirLiteralValue *row = xr_hir_tree_append(b->tree, XR_HIR_TABLE_LITERALS, 1);
    if (row) {
        *row = value;
        node_at(b, node)->data = row_count(b, XR_HIR_TABLE_LITERALS);
    }
    return node;
}

/* The unit fixes the type even if another declaration hides its name.
 * Keep the magnitude unsigned until the sign is known, including 2^63. */
static XrHirId build_duration(HirBuilder *b, const AstNode *syntax, const LiteralNode *literal, bool negative) {
    XrHirLiteralValue value = {0};
    value.bits = negative ? UINT64_C(0) - literal->int_bits : literal->int_bits;
    value.flags = !negative && literal->int_overflows_i64 ? XR_HIR_LITERAL_UNSIGNED_ONLY : 0;
    value.text = xr_hir_tree_intern(b->tree, literal->decimal_text, literal->decimal_length);
    value.made = find_ambient(b, text_of(b, "Duration"), true);
    XrHirId node = literal_node(b, XR_HIR_NODE_DURATION, syntax, value);
    if (negative) map_syntax(b, syntax->as.unary.operand, node);
    return node;
}

static XrHirId build_literal(HirBuilder *b, const AstNode *syntax) {
    const LiteralNode *literal = &syntax->as.literal;
    XrHirLiteralValue value = {0};
    switch (syntax->type) {
    case AST_LITERAL_NULL:
        return open_node(b, XR_HIR_NODE_NULL, syntax);
    case AST_LITERAL_TRUE: case AST_LITERAL_FALSE: {
        XrHirId node = open_node(b, XR_HIR_NODE_BOOL, syntax);
        node_at(b, node)->data = syntax->type == AST_LITERAL_TRUE;
        return node;
    }
    case AST_LITERAL_DURATION:
        return build_duration(b, syntax, literal, false);
    case AST_LITERAL_INT: case AST_LITERAL_FLOAT:
        value.bits = literal->int_bits;
        if (syntax->type == AST_LITERAL_FLOAT)
            memcpy(&value.bits, &literal->raw_value.float_val, sizeof(value.bits));
        if (literal->decimal_text)
            value.text = xr_hir_tree_intern(b->tree, literal->decimal_text, literal->decimal_length);
        value.flags = literal->int_overflows_i64 ? XR_HIR_LITERAL_UNSIGNED_ONLY : 0;
        return literal_node(b, syntax->type == AST_LITERAL_INT ? XR_HIR_NODE_INT : XR_HIR_NODE_FLOAT, syntax, value);
    case AST_LITERAL_RUNE:
        value.bits = literal->raw_value.rune_val;
        return literal_node(b, XR_HIR_NODE_RUNE, syntax, value);
    case AST_LITERAL_REGEX:
        value.text = text_of(b, literal->raw_value.regex_pattern);
        return literal_node(b, XR_HIR_NODE_REGEX, syntax, value);
    case AST_FIXED_BYTES_LITERAL:
        value.text = xr_hir_tree_intern(b->tree, (const char *)syntax->as.fixed_bytes_literal.payload,
            syntax->as.fixed_bytes_literal.payload_length);
        value.flags = syntax->as.fixed_bytes_literal.append_nul ? XR_HIR_LITERAL_NUL_TERMINATED : 0;
        return literal_node(b, XR_HIR_NODE_BYTES, syntax, value);
    default:
        value.text = xr_hir_tree_intern(b->tree, literal->raw_value.string_val, literal->string_length);
        value.flags = literal->is_template_chunk ? XR_HIR_LITERAL_TEMPLATE_CHUNK : 0;
        return literal_node(b, XR_HIR_NODE_STRING, syntax, value);
    }
}

static XrHirId build_template(HirBuilder *b, const AstNode *syntax) {
    const TemplateStringNode *text = &syntax->as.template_str;
    XrHirId node = open_node(b, XR_HIR_NODE_CONCAT, syntax);
    uint32_t mark = children_begin(b);
    for (int i = 0; i < text->part_count && healthy(b); ++i) {
        const AstNode *part = text->parts[i];
        if (part && part->type == AST_LITERAL_STRING && part->as.literal.is_template_chunk) {
            add_child(b, build(b, part));
            continue;
        }
        XrHirId format = open_hidden(b, XR_HIR_NODE_FORMAT, part);
        add_child(b, close_node(b, format, build(b, part), 0, 0, 1));
    }
    return children_end(b, node, mark);
}

/* ---- Operators ---- */

static uint32_t operator_of(AstNodeType type) {
    switch (type) {
    case AST_BINARY_ADD: return XR_HIR_ADD;
    case AST_BINARY_SUB: return XR_HIR_SUBTRACT;
    case AST_BINARY_MUL: return XR_HIR_MULTIPLY;
    case AST_BINARY_DIV: return XR_HIR_DIVIDE;
    case AST_BINARY_MOD: return XR_HIR_REMAINDER;
    case AST_BINARY_BAND: return XR_HIR_BIT_AND;
    case AST_BINARY_BOR: return XR_HIR_BIT_OR;
    case AST_BINARY_BXOR: return XR_HIR_BIT_XOR;
    case AST_BINARY_LSHIFT: return XR_HIR_SHIFT_LEFT;
    case AST_BINARY_RSHIFT: return XR_HIR_SHIFT_RIGHT;
    case AST_BINARY_EQ: return XR_HIR_EQUAL;
    case AST_BINARY_NE: return XR_HIR_UNEQUAL;
    case AST_BINARY_LT: return XR_HIR_LESS;
    case AST_BINARY_LE: return XR_HIR_LESS_EQUAL;
    case AST_BINARY_GT: return XR_HIR_GREATER;
    case AST_BINARY_GE: return XR_HIR_GREATER_EQUAL;
    case AST_BINARY_AND: return XR_HIR_AND;
    case AST_BINARY_OR: return XR_HIR_OR;
    case AST_UNARY_NEG: return XR_HIR_NEGATE;
    case AST_UNARY_NOT: return XR_HIR_NOT;
    case AST_UNARY_BNOT: return XR_HIR_COMPLEMENT;
    default: return XR_HIR_OPERATOR_COUNT;
    }
}

static bool is_binary(AstNodeType type) {
    return type >= AST_BINARY_ADD && type <= AST_BINARY_OR;
}

/* The parser builds `a + b + c + ...` without recursion, so a long sum is as
 * deep as it is long. Walk its left side with a loop for the same reason. */
static XrHirId build_binary(HirBuilder *b, const AstNode *syntax) {
    uint32_t mark = b->spine_count;
    XrHirId outermost = 0, inner = 0;
    for (const AstNode *at = syntax; healthy(b); at = at->as.binary.left) {
        if (!at || !is_binary(at->type)) {
            inner = build(b, at);
            break;
        }
        uint32_t op = operator_of(at->type);
        XrHirId node = open_node(b, op >= XR_HIR_AND ? XR_HIR_NODE_LOGICAL : XR_HIR_NODE_BINARY, at);
        node_at(b, node)->data = op;
        if (at == syntax)
            outermost = node;
        if (xr_hir_tree_reserve(b->tree, (void **)&b->spine, &b->spine_capacity, b->spine_count + 1,
                sizeof(*b->spine)))
            b->spine[b->spine_count++] = at;
    }
    while (b->spine_count > mark && healthy(b)) {
        const AstNode *at = b->spine[--b->spine_count];
        XrHirId node = outermost + (b->spine_count - mark);
        inner = close_node(b, node, inner, build(b, at->as.binary.right), 0, 2);
    }
    b->spine_count = mark;
    return outermost;
}

static XrHirId build_unary(HirBuilder *b, XrHirNodeKind kind, const AstNode *syntax, const AstNode *operand) {
    XrHirId node = open_node(b, kind, syntax);
    if (kind == XR_HIR_NODE_UNARY)
        node_at(b, node)->data = operator_of(syntax->type);
    return close_node(b, node, build(b, operand), 0, 0, 1);
}

static XrHirId build_typed(HirBuilder *b, const AstNode *syntax) {
    bool cast = syntax->type == AST_AS_EXPR;
    XrHirId node = open_node(b, cast ? XR_HIR_NODE_CAST : XR_HIR_NODE_TYPE_TEST, syntax);
    if (cast && syntax->as.as_expr.is_safe)
        node_at(b, node)->flags |= XR_HIR_FLAG_SAFE;
    XrHirId value = build(b, cast ? syntax->as.as_expr.expr : syntax->as.is_expr.expr);
    XrHirSyntaxId type = type_syntax(b, cast ? syntax->as.as_expr.type : syntax->as.is_expr.type);
    node_at(b, node)->data = type;
    return close_node(b, node, value, 0, 0, 1);
}

/* ---- Names ---- */

/* `at` is where the ref of a place is written, if it has one. */
static void mark_place(HirBuilder *b, XrHirId node, const char *name, XrNameSpan at) {
    if (!at.line)
        return;
    uint32_t mark = member_row(b, name, at);
    node_at(b, node)->flags |= XR_HIR_FLAG_MARKED;
    node_at(b, node)->member = mark;
}

static XrHirId build_variable(HirBuilder *b, const AstNode *syntax) {
    XrHirId node = open_node(b, XR_HIR_NODE_REFERENCE, syntax);
    refer(b, node, syntax->as.variable.name, span_of(syntax));
    mark_place(b, node, syntax->as.variable.name, syntax->as.variable.access_marker_span);
    const XrHirDefId named = node_at(b, node)->flags & XR_HIR_FLAG_MARKED ? node_at(b, node)->data : 0;
    if (named && def_at(b, named)->kind == XR_HIR_DEF_BINDING)
        def_at(b, named)->flags |= XR_HIR_DEF_REFERRED;
    return node;
}

/* A place the source names without a syntax node of its own, as in `x = 1`. */
static XrHirId name_place(HirBuilder *b, const AstNode *origin, const char *name, XrHirSpan at) {
    XrHirId node = open_hidden(b, XR_HIR_NODE_REFERENCE, origin);
    set_span(b, node, at);
    refer(b, node, name, at);
    return node;
}

static XrHirId name_receiver(HirBuilder *b, XrHirId node) {
    node_at(b, node)->data = b->receiver;
    note_capture(b, node, b->receiver);
    return node;
}

static XrHirId build_this(HirBuilder *b, const AstNode *syntax) {
    if (!b->receiver)
        return poison(b, syntax, XR_HIR_NODE_THIS, XR_HIR_POISON_NO_RECEIVER, NULL);
    XrHirId node = open_node(b, XR_HIR_NODE_THIS, syntax);
    mark_place(b, node, NULL, syntax->as.this_expr.access_marker_span);
    return name_receiver(b, node);
}

/* The definition an expression names, once imports and aliases are followed. */
static XrHirDefId named_by(HirBuilder *b, XrHirId node) {
    const XrHirNode *row = node_at(b, node);
    if (row->kind == XR_HIR_NODE_REFERENCE)
        return subject_of(b, row->data);
    if (row->kind == XR_HIR_NODE_TYPE_NAME && row->data)
        return subject_of(b, type_at(b, row->data)->target);
    if (row->kind == XR_HIR_NODE_SPECIALIZE) {
        XrHirDefId type = named_by(b, ((const XrHirId *)b->tree->tables[XR_HIR_TABLE_LINKS].rows)[row->first]);
        return names_type(def_at(b, type)->kind) ? type : 0;
    }
    return 0;
}

/* `object.name`. A module, a type or an enum decides its member by name. A
 * value needs its type first and keeps a FIELD. In a module that the compiler
 * wrote, `Type.field` is the default of the field. */
static XrHirId select_member(HirBuilder *b, XrHirId node, XrHirId object, const char *name, XrNameSpan span) {
    uint32_t member = member_row(b, name, span);
    if (!healthy(b))
        return 0;
    XrHirTextId text = text_of(b, name);
    XrHirDefId owner = named_by(b, object), target = 0;
    uint32_t kind = def_at(b, owner)->kind;
    node_at(b, node)->member = member;
    if (kind == XR_HIR_DEF_MODULE) {
        target = find_export(b, owner, text, false);
        if (!target) {
            unresolved(b, node, 0, XR_HIR_POISON_UNKNOWN_EXPORT, text, name_span(span.line, span.column, name));
            spell(b, owner, text, false, name_span(span.line, span.column, name));
        }
    } else if (kind == XR_HIR_DEF_BUILTIN_NAMESPACE) {
        target = find_in_space(b, owner, text);
    } else if (kind >= XR_HIR_DEF_CLASS && kind <= XR_HIR_DEF_INTERFACE) {
        target = xr_hir_tree_name_find(b->tree, owner, text);
        const XrHirDefinition *found = def_at(b, target);
        if (found->kind != XR_HIR_DEF_VARIANT && !(found->flags & XR_HIR_DEF_STATIC) &&
            (found->kind != XR_HIR_DEF_FIELD || !b->input->modules[b->module].host))
            target = 0;
    }
    if (target) {
        node_at(b, node)->kind = XR_HIR_NODE_REFERENCE;
        node_at(b, node)->data = target;
        if (member)
            ((XrHirMemberName *)b->tree->tables[XR_HIR_TABLE_MEMBERS].rows)[member - 1].target = target;
    }
    return close_node(b, node, object, 0, 0, 1);
}

static XrHirId build_member(HirBuilder *b, const AstNode *syntax) {
    const MemberAccessNode *access = &syntax->as.member_access;
    XrHirId node = open_node(b, XR_HIR_NODE_FIELD, syntax);
    XrHirId object = build(b, access->object);
    return select_member(b, node, object, access->name, access->name_span);
}

static XrHirId build_slice(HirBuilder *b, const AstNode *syntax) {
    XrHirId node = open_node(b, XR_HIR_NODE_SLICE, syntax);
    XrHirId source = build(b, syntax->as.slice_expr.source);
    XrHirId start = build(b, syntax->as.slice_expr.start);
    return close_node(b, node, source, start, build(b, syntax->as.slice_expr.end), 3);
}

static XrHirId build_pair(HirBuilder *b, XrHirNodeKind kind, const AstNode *syntax, const AstNode *first,
    const AstNode *second) {
    XrHirId node = open_node(b, kind, syntax);
    XrHirId left = build(b, first);
    return close_node(b, node, left, build(b, second), 0, 2);
}

/* ---- Calls ---- */

typedef struct HirArguments {
    AstNode *const *values;
    const XrCallArgAccess *accesses;
    const XrCallArgLabel *labels;
    int count;
} HirArguments;

static bool is_nominal(uint32_t kind) {
    return kind >= XR_HIR_DEF_CLASS && kind <= XR_HIR_DEF_INTERFACE;
}

static XrHirDefId enclosing_type(HirBuilder *b, XrHirDefId function) {
    while (function && !is_nominal(def_at(b, function)->kind))
        function = def_at(b, function)->parent;
    return function;
}

static XrHirCallForm call_form(HirBuilder *b, XrHirId callee, XrHirDefId *target) {
    const XrHirNode *row = node_at(b, callee);
    if (row->kind == XR_HIR_NODE_SPECIALIZE)
        return XR_HIR_CALL_INDIRECT;
    if (row->kind == XR_HIR_NODE_SUPER) {
        *target = enclosing_type(b, b->function);
        return XR_HIR_CALL_SUPER;
    }
    if (row->kind == XR_HIR_NODE_FIELD)
        return XR_HIR_CALL_METHOD;
    *target = named_by(b, callee);
    switch (def_at(b, *target)->kind) {
    case XR_HIR_DEF_FUNCTION: case XR_HIR_DEF_METHOD: return XR_HIR_CALL_DIRECT;
    case XR_HIR_DEF_BUILTIN_FUNCTION: return XR_HIR_CALL_BUILTIN;
    default:
        /* A function makes a Regex, for the matching of one that is ready must
         * not hold the code that reads patterns. */
        if (is_ambient_class(b, *target) && def_at(b, *target)->name == text_of(b, "Regex")) {
            *target = xr_hir_tree_library_file(b->tree, b->module, "prelude/regex.xr", "regexOf");
            return XR_HIR_CALL_DIRECT;
        }
        if (names_type(def_at(b, *target)->kind))
            return XR_HIR_CALL_CONSTRUCT;
        *target = 0;
        return XR_HIR_CALL_INDIRECT;
    }
}

static XrHirId finish_call(HirBuilder *b, XrHirId node, XrHirId callee, XrHirSyntaxId types,
    const HirArguments *arguments) {
    XrHirDefId target = 0;
    XrHirCallForm form = call_form(b, callee, &target);
    uint32_t count = arguments->count > 0 ? (uint32_t)arguments->count : 0;
    uint32_t first = row_count(b, XR_HIR_TABLE_ARGUMENTS);
    for (uint32_t i = 0; i < count && healthy(b); ++i) {
        const XrCallArgLabel *label = arguments->labels ? &arguments->labels[i] : NULL;
        XrHirTextId text = label ? text_of(b, label->name) : 0;
        XrHirArgument *row = xr_hir_tree_append(b->tree, XR_HIR_TABLE_ARGUMENTS, 1);
        if (!row)
            break;
        row->access = arguments->accesses ? (uint32_t)arguments->accesses[i] : XR_CALL_ARG_PLAIN;
        row->label = text;
        row->line = label && label->span.line > 0 ? (uint32_t)label->span.line : 0;
        row->column = label && label->span.column > 0 ? (uint32_t)label->span.column : 0;
    }
    XrHirCall *call = xr_hir_tree_append(b->tree, XR_HIR_TABLE_CALLS, 1);
    if (call) {
        *call = (XrHirCall){.form = form, .target = target, .arguments = types, .first_argument = first};
        node_at(b, node)->data = row_count(b, XR_HIR_TABLE_CALLS);
    }
    uint32_t mark = children_begin(b);
    add_child(b, callee);
    add_children(b, arguments->values, arguments->count);
    return children_end(b, node, mark);
}

static HirArguments call_arguments(const AstNode *syntax) {
    const CallExprNode *call = &syntax->as.call_expr;
    return (HirArguments){call->arguments, call->arg_accesses, call->arg_labels, call->arg_count};
}

static XrHirId build_call(HirBuilder *b, const AstNode *syntax) {
    XrHirId node = open_node(b, XR_HIR_NODE_CALL, syntax);
    XrHirId callee = build(b, syntax->as.call_expr.callee);
    XrHirSyntaxId types = type_list(b, syntax->as.call_expr.type_args, syntax->as.call_expr.type_arg_count);
    HirArguments arguments = call_arguments(syntax);
    return finish_call(b, node, callee, types, &arguments);
}

/* `Box<i64>(1)`, and `Result<i64>` where it only qualifies a member. */
static XrHirId build_new(HirBuilder *b, const AstNode *syntax) {
    const NewExprNode *made = &syntax->as.new_expr;
    bool names_only = made->is_type_namespace;
    XrHirId node = names_only ? 0 : open_node(b, XR_HIR_NODE_CALL, syntax);
    XrHirId callee = names_only ? open_node(b, XR_HIR_NODE_TYPE_NAME, syntax) :
        open_hidden(b, XR_HIR_NODE_TYPE_NAME, syntax);
    XrHirSyntaxId type = open_type(b, XR_HIR_SYNTAX_NAMED);
    XrHirSpan at = span_of(syntax);
    XrHirDefId target = 0;
    XrHirTextId name = text_of(b, made->class_name);
    if (made->module_name) {
        XrHirDefId module = subject_of(b, find_name(b, text_of(b, made->module_name), false));
        target = def_at(b, module)->kind == XR_HIR_DEF_MODULE ? find_export(b, module, name, false) : 0;
    } else {
        target = find_name(b, name, false);
    }
    set_type_name(b, type, made->module_name, made->class_name);
    if (healthy(b)) {
        type_at(b, type)->target = target;
        type_at(b, type)->range = at;
        type_at(b, type)->line = at.line;
        type_at(b, type)->column = at.column;
        node_at(b, callee)->data = type;
        if (!target) {
            unresolved(b, 0, type, XR_HIR_POISON_UNKNOWN_NAME, name, at);
            XrHirSpan last = at;
            last.column += made->module_name ? (uint32_t)strlen(made->module_name) + 1 : 0;
            spell_type(b, text_of(b, made->module_name), at, name, last, false);
        }
    }
    uint32_t mark = children_begin(b);
    for (int i = 0; i < made->type_arg_count && healthy(b); ++i)
        add_child(b, type_syntax(b, made->type_args[i]));
    close_type(b, type, mark);
    HirArguments arguments = {made->arguments, made->arg_accesses, made->arg_labels, made->arg_count};
    return names_only ? callee : finish_call(b, node, callee, 0, &arguments);
}

static XrHirId build_super(HirBuilder *b, const AstNode *syntax) {
    const SuperCallNode *call = &syntax->as.super_call;
    XrHirId node = open_node(b, XR_HIR_NODE_CALL, syntax);
    XrHirId callee = open_hidden(b, XR_HIR_NODE_SUPER, syntax);
    if (call->method_name) {
        uint32_t member = member_row(b, call->method_name, call->name_span);
        node_at(b, callee)->member = member;
    }
    HirArguments arguments = {call->arguments, call->arg_accesses, call->arg_labels, call->arg_count};
    return finish_call(b, node, callee, 0, &arguments);
}

static XrHirId build_specialize(HirBuilder *b, const AstNode *syntax) {
    const FunctionRefNode *named = &syntax->as.function_ref;
    XrHirId node = open_node(b, XR_HIR_NODE_SPECIALIZE, syntax);
    XrHirId callee = build(b, named->callee);
    XrHirSyntaxId types = type_list(b, named->type_args, named->type_arg_count);
    node_at(b, node)->data = types;
    return close_node(b, node, callee, 0, 0, 1);
}

/* ---- Optional chains ---- */

/* A chain is every link after the first `?.`. All of them share one scope. */
static bool is_chain_link(const AstNode *syntax) {
    while (syntax && syntax->type == AST_CALL_EXPR)
        syntax = syntax->as.call_expr.callee;
    return syntax && syntax->type == AST_OPTIONAL_CHAIN;
}

static XrHirId build_link(HirBuilder *b, const AstNode *syntax, bool outermost);

static XrHirId build_chain_object(HirBuilder *b, const AstNode *syntax) {
    const OptionalChainNode *link = &syntax->as.optional_chain;
    XrHirId bind = link->implicit_link ? 0 : open_hidden(b, XR_HIR_NODE_OPTIONAL_BIND, syntax);
    XrHirId object = is_chain_link(link->object) ? build_link(b, link->object, false) : build(b, link->object);
    return bind ? close_node(b, bind, object, 0, 0, 1) : object;
}

static XrHirId build_link(HirBuilder *b, const AstNode *syntax, bool outermost) {
    enum { LINK_MEMBER, LINK_INDEX, LINK_METHOD, LINK_CALL };
    if (++b->depth > HIR_DEPTH_LIMIT)
        fail(b, XR_COMPILE_RESOURCE_OVERFLOW);
    XrHirId node = 0;
    if (!healthy(b)) {
        --b->depth;
        return 0;
    }
    if (syntax->type == AST_CALL_EXPR) {
        const AstNode *callee_syntax = syntax->as.call_expr.callee;
        node = outermost ? open_hidden(b, XR_HIR_NODE_CALL, syntax) : open_node(b, XR_HIR_NODE_CALL, syntax);
        XrHirId callee = build_link(b, callee_syntax, false);
        XrHirSyntaxId types = type_list(b, syntax->as.call_expr.type_args, syntax->as.call_expr.type_arg_count);
        HirArguments arguments = call_arguments(syntax);
        node = finish_call(b, node, callee, types, &arguments);
        --b->depth;
        return node;
    }
    const OptionalChainNode *link = &syntax->as.optional_chain;
    if (link->chain_type == LINK_CALL) {
        node = build_chain_object(b, syntax);
        if (!outermost) {
            map_syntax(b, syntax, node);
            if (node && !link->implicit_link)
                node_at(b, node)->flags &= ~(uint32_t)XR_HIR_FLAG_SYNTHESIZED;
        }
    } else {
        XrHirNodeKind kind = link->chain_type == LINK_INDEX ? XR_HIR_NODE_INDEX : XR_HIR_NODE_FIELD;
        node = outermost ? open_hidden(b, kind, syntax) : open_node(b, kind, syntax);
        XrHirId object = build_chain_object(b, syntax);
        node = kind == XR_HIR_NODE_INDEX ?
            close_node(b, node, object, build(b, link->index), 0, 2) :
            select_member(b, node, object, link->name, link->name_span);
    }
    if (link->implicit_link)
        node_at(b, node)->flags |= XR_HIR_FLAG_IMPLICIT_LINK;
    --b->depth;
    return node;
}

static XrHirId build_chain(HirBuilder *b, const AstNode *syntax) {
    XrHirId scope = open_node(b, XR_HIR_NODE_OPTIONAL_SCOPE, syntax);
    return close_node(b, scope, build_link(b, syntax, true), 0, 0, 1);
}

/* ---- Collections and constructed values ---- */

static XrHirId build_elements(HirBuilder *b, const AstNode *syntax) {
    if (syntax->type == AST_ARRAY_LITERAL && syntax->as.array_literal.is_repeat)
        return build_pair(b, XR_HIR_NODE_ARRAY_REPEAT, syntax, syntax->as.array_literal.repeat_value,
            syntax->as.array_literal.repeat_count);
    bool array = syntax->type == AST_ARRAY_LITERAL;
    XrHirId node = open_node(b, array ? XR_HIR_NODE_ARRAY : XR_HIR_NODE_TUPLE, syntax);
    const XrExpressionSpan *spans = array ? syntax->as.array_literal.element_spans : NULL;
    uint32_t first;
    XrHirSpan *rows = range_rows(b, spans ? syntax->as.array_literal.count : 0, &first);
    for (int i = 0; rows && i < syntax->as.array_literal.count; ++i)
        rows[i] = (XrHirSpan){(uint32_t)spans[i].start.line, (uint32_t)spans[i].start.column,
            (uint32_t)spans[i].end.line, (uint32_t)spans[i].end.column};
    node_at(b, node)->data = first;
    uint32_t mark = children_begin(b);
    if (array)
        add_children(b, syntax->as.array_literal.elements, syntax->as.array_literal.count);
    else
        add_children(b, syntax->as.tuple_literal.elements, syntax->as.tuple_literal.count);
    return children_end(b, node, mark);
}

static XrHirId build_map(HirBuilder *b, const AstNode *syntax) {
    const MapLiteralNode *map = &syntax->as.map_literal;
    XrHirId node = open_node(b, XR_HIR_NODE_MAP, syntax);
    uint32_t first;
    XrHirSpan *rows = range_rows(b, map->entry_spans && map->count > 0 && map->count < INT32_MAX / 2 ?
        map->count * 2 : 0, &first);
    for (int i = 0; rows && i < map->count; ++i) {
        const XrMapLiteralEntrySpan *entry = &map->entry_spans[i];
        rows[2 * i] = (XrHirSpan){(uint32_t)entry->key.line, (uint32_t)entry->key.column, 0, 0};
        rows[2 * i + 1] = (XrHirSpan){(uint32_t)entry->value.line, (uint32_t)entry->value.column,
            (uint32_t)entry->value_end.line, (uint32_t)entry->value_end.column};
    }
    node_at(b, node)->data = first;
    uint32_t mark = children_begin(b);
    for (int i = 0; i < map->count && healthy(b); ++i) {
        add_child(b, build(b, map->keys[i]));
        add_child(b, build(b, map->values[i]));
    }
    return children_end(b, node, mark);
}

/* The written fields keep source order; a declaration's slots come later. */
static XrHirId build_fields(HirBuilder *b, const AstNode *syntax) {
    bool variant = syntax->type == AST_ENUM_CONSTRUCT;
    const EnumConstructNode *made = &syntax->as.enum_construct;
    const StructLiteralNode *value = &syntax->as.struct_literal;
    XrHirId node = open_node(b, variant ? XR_HIR_NODE_VARIANT : XR_HIR_NODE_AGGREGATE, syntax);
    bool applies = !variant && value->type_arg_count > 0;
    XrHirId applied = applies ? open_hidden(b, XR_HIR_NODE_SPECIALIZE, value->type_path) : 0;
    XrHirId path = build(b, variant ? made->variant_path : value->type_path);
    int count = variant ? made->field_count : value->field_count;
    uint32_t members = member_rows(b, variant ? made->field_names : value->field_names,
        variant ? made->field_name_spans : value->field_name_spans, count);
    XrHirSyntaxId types = variant ? 0 : type_list(b, value->type_args, value->type_arg_count);
    find_members(b, named_by(b, path), members, count);
    if (applies) {
        node_at(b, applied)->data = types;
        path = close_node(b, applied, path, 0, 0, 1);
    }
    node_at(b, node)->data = members;
    uint32_t mark = children_begin(b);
    add_child(b, path);
    add_children(b, variant ? made->field_values : value->field_values, count);
    return children_end(b, node, mark);
}

/* ---- Assignment ---- */

static XrHirId build_assign(HirBuilder *b, const AstNode *syntax) {
    XrHirId node = open_node(b, XR_HIR_NODE_ASSIGN, syntax), place = 0;
    const AstNode *value = NULL;
    if (syntax->type == AST_ASSIGNMENT) {
        const char *name = syntax->as.assignment.name;
        const XrHirSpan at = name_span(syntax->line, syntax->column, name);
        if (b->receiver && !strcmp(name, "this")) {
            place = open_hidden(b, XR_HIR_NODE_THIS, syntax);
            set_span(b, place, at);
            name_receiver(b, place);
        } else {
            place = name_place(b, syntax, name, at);
        }
        value = syntax->as.assignment.value;
    } else if (syntax->type == AST_MEMBER_SET) {
        const MemberSetNode *set = &syntax->as.member_set;
        place = open_hidden(b, XR_HIR_NODE_FIELD, syntax);
        XrHirId object = build(b, set->object);
        place = select_member(b, place, object, set->member, set->name_span);
        value = set->value;
    } else {
        const IndexSetNode *set = &syntax->as.index_set;
        place = open_hidden(b, XR_HIR_NODE_INDEX, syntax);
        XrHirId object = build(b, set->array);
        place = close_node(b, place, object, build(b, set->index), 0, 2);
        value = set->value;
    }
    return close_node(b, node, place, build(b, value), 0, 2);
}

static XrHirId held_value(HirBuilder *b, const AstNode *origin, XrHirId holder) {
    XrHirId held = open_hidden(b, XR_HIR_NODE_HELD, origin);
    node_at(b, held)->data = holder;
    return held;
}

static uint32_t compound_operator(XrTokenType token) {
    switch (token) {
    case TK_PLUS_ASSIGN: return XR_HIR_ADD;
    case TK_MINUS_ASSIGN: return XR_HIR_SUBTRACT;
    case TK_MUL_ASSIGN: return XR_HIR_MULTIPLY;
    case TK_DIV_ASSIGN: return XR_HIR_DIVIDE;
    case TK_MOD_ASSIGN: return XR_HIR_REMAINDER;
    case TK_AND_ASSIGN: return XR_HIR_BIT_AND;
    case TK_OR_ASSIGN: return XR_HIR_BIT_OR;
    case TK_XOR_ASSIGN: return XR_HIR_BIT_XOR;
    case TK_LSHIFT_ASSIGN: return XR_HIR_SHIFT_LEFT;
    case TK_RSHIFT_ASSIGN: return XR_HIR_SHIFT_RIGHT;
    default: return XR_HIR_OPERATOR_COUNT;
    }
}

/* `place op= value`: the place is prepared once, read once and written once. */
static XrHirId build_update(HirBuilder *b, const AstNode *syntax) {
    bool step = syntax->type == AST_INC || syntax->type == AST_DEC;
    const CompoundAssignmentNode *compound = &syntax->as.compound_assignment;
    uint32_t op = !step ? compound_operator(compound->op) : syntax->type == AST_INC ? XR_HIR_ADD : XR_HIR_SUBTRACT;
    if (op == XR_HIR_OPERATOR_COUNT)
        return poison(b, syntax, XR_HIR_NODE_UPDATE, XR_HIR_POISON_BAD_SYNTAX, NULL);
    XrHirId node = open_node(b, XR_HIR_NODE_UPDATE, syntax), place = 0;
    node_at(b, node)->flags |= step ? XR_HIR_FLAG_STEP : XR_HIR_FLAG_COMPOUND;
    if (!step && compound->index) {
        place = open_hidden(b, XR_HIR_NODE_INDEX, syntax);
        XrHirId object = build(b, compound->object);
        place = close_node(b, place, object, build(b, compound->index), 0, 2);
    } else if (!step && compound->object) {
        place = open_hidden(b, XR_HIR_NODE_FIELD, syntax);
        XrHirId object = build(b, compound->object);
        place = select_member(b, place, object, compound->name, compound->name_span);
    } else {
        const char *name = step ? syntax->as.inc.name : compound->name;
        XrHirSpan at = step ? name_span(syntax->line, syntax->column, name) :
            name_span(compound->name_span.line, compound->name_span.column, name);
        place = name_place(b, syntax, name, at);
    }
    XrHirId combined = open_hidden(b, XR_HIR_NODE_BINARY, syntax);
    node_at(b, combined)->data = op;
    if (!step && op <= XR_HIR_REMAINDER) {
        const XrNameSpan symbol = compound->operator_span;
        set_span(b, combined, (XrHirSpan){symbol.line, symbol.column, symbol.line, symbol.column + 2});
        node_at(b, combined)->flags |= XR_HIR_FLAG_COMPOUND;
    }
    XrHirId held = held_value(b, syntax, node), value = 0;
    if (step) {
        value = open_hidden(b, XR_HIR_NODE_INT, syntax);
        XrHirLiteralValue *one = xr_hir_tree_append(b->tree, XR_HIR_TABLE_LITERALS, 1);
        if (one) {
            one->bits = 1;
            node_at(b, value)->data = row_count(b, XR_HIR_TABLE_LITERALS);
        }
    } else {
        value = build(b, compound->value);
    }
    close_node(b, combined, held, value, 0, 2);
    return close_node(b, node, place, combined, 0, 2);
}

/* ---- Tasks and control inside expressions ---- */

static XrHirId build_go(HirBuilder *b, const AstNode *syntax) {
    const GoExprNode *go = &syntax->as.go_expr;
    XrHirId node = open_node(b, XR_HIR_NODE_GO, syntax);
    XrHirTextId name = text_of(b, go->name);
    node_at(b, node)->data = name;
    node_at(b, node)->flags |= (go->main_domain ? XR_HIR_FLAG_MAIN : 0u) |
        (go->background ? XR_HIR_FLAG_BACKGROUND : 0u) | (go->pinned ? XR_HIR_FLAG_PINNED : 0u) |
        (go->link_mode == XR_LINK_LINKED ? XR_HIR_FLAG_LINKED : 0u);
    return close_node(b, node, build(b, go->expr), 0, 0, 1);
}

static XrHirId build_await(HirBuilder *b, const AstNode *syntax) {
    const AwaitExprNode *wait = &syntax->as.await_expr;
    XrHirId node = open_node(b, XR_HIR_NODE_AWAIT, syntax);
    node_at(b, node)->flags |= (wait->is_all ? XR_HIR_FLAG_ALL : 0u) | (wait->is_any ? XR_HIR_FLAG_ANY : 0u) |
        (wait->is_any_success ? XR_HIR_FLAG_ANY_SUCCESS : 0u);
    XrHirId value = build(b, wait->expr), timeout = build(b, wait->timeout);
    return close_node(b, node, value, timeout, build(b, wait->into), 3);
}

static XrHirId build_conditional(HirBuilder *b, const AstNode *syntax) {
    XrHirId node = open_node(b, XR_HIR_NODE_CONDITIONAL, syntax);
    XrHirId condition = build(b, syntax->as.ternary.condition);
    XrHirId chosen = build(b, syntax->as.ternary.true_expr);
    return close_node(b, node, condition, chosen, build(b, syntax->as.ternary.false_expr), 3);
}

static XrHirId build_range(HirBuilder *b, const AstNode *syntax) {
    XrHirId node = build_pair(b, XR_HIR_NODE_RANGE, syntax, syntax->as.range.start, syntax->as.range.end);
    if (syntax->as.range.inclusive_end)
        node_at(b, node)->flags |= XR_HIR_FLAG_INCLUSIVE;
    return node;
}

static XrHirId build_try(HirBuilder *b, const AstNode *syntax) {
    XrHirId node = build_unary(b, XR_HIR_NODE_TRY, syntax, syntax->as.try_expr.operand);
    if (syntax->as.try_expr.mode == XR_TRY_ASSERT)
        node_at(b, node)->flags |= XR_HIR_FLAG_ASSERT;
    return node;
}
