/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_statement.inc.c - Statements, patterns and the one dispatcher
 *
 * KEY CONCEPT:
 *   A name becomes visible after its own initial value and leaves with its
 *   block. Functions declared in a block are visible in all of it.
 */
static XrHirId build_function(HirBuilder *b, const AstNode *syntax, XrHirDefId definition);
static XrHirId build_item(HirBuilder *b, const AstNode *syntax, XrHirDefId definition);
static XrHirDefId declare_item(HirBuilder *b, const AstNode *syntax, XrHirDefId parent);
static XrHirDefId declare_binding(HirBuilder *b, const char *name, const AstNode *origin, XrHirSpan range,
    uint32_t flags);
static void finish_binding(HirBuilder *b, const AstNode *syntax, XrHirDefId definition);

/* ---- Bindings ---- */

/* `node` declares a local that later statements see from here on. */
static XrHirId bind_name(HirBuilder *b, XrHirId node, const char *name, const AstNode *origin, XrHirSpan range,
    uint32_t flags) {
    XrHirDefId definition = declare_binding(b, name, origin, range, flags);
    node_at(b, node)->data = definition;
    def_at(b, definition)->node = node;
    def_at(b, definition)->whole = b->whole;
    return node;
}

static bool is_declared(HirBuilder *b, XrHirTextId name) {
    XrHirDefId known = find_local(b, name, false);
    if (!known)
        known = xr_hir_tree_name_find(b->tree, b->module_def, name);
    return known && !(def_at(b, known)->flags & XR_HIR_DEF_FORWARD);
}

static XrHirId build_binding(HirBuilder *b, const AstNode *syntax) {
    const VarDeclNode *var = &syntax->as.var_decl;
    XrHirId node = open_node(b, XR_HIR_NODE_BIND, syntax);
    XrHirSpan range = name_span(syntax->line, syntax->column, var->name);
    uint32_t flags = (var->is_const ? 0 : XR_HIR_DEF_MUTABLE) | (var->borrows ? XR_HIR_DEF_BORROWED : 0u);
    /* A local function value may call itself, unless the name already means
     * something outside. */
    bool names_itself = var->initializer && var->initializer->type == AST_FUNCTION_EXPR &&
        b->function != b->module_def && !is_declared(b, text_of(b, var->name));
    if (names_itself)
        bind_name(b, node, var->name, syntax, range, flags);
    close_node(b, node, build(b, var->initializer), 0, 0, 1);
    XrHirSyntaxId type = type_syntax(b, var->type_annotation);
    if (!names_itself)
        bind_name(b, node, var->name, syntax, range, flags);
    XrHirDefId definition = node_at(b, node)->data;
    def_at(b, definition)->type = type;
    finish_binding(b, syntax, definition);
    return node;
}

/* Every element takes its part of a value that was evaluated once. With
 * `declares` set an element is a new name, otherwise an existing place. */
static void destructure_elements(HirBuilder *b, XrHirId holder, const XrDestructurePattern *pattern,
    const AstNode *origin, bool declares, uint32_t flags) {
    bool array = pattern->type == PATTERN_ARRAY;
    int count = array || pattern->type == PATTERN_TUPLE ? pattern->as.array.element_count : 0;
    node_at(b, holder)->flags |= (array ? XR_HIR_FLAG_ARRAY_FORM : 0u) | (declares ? XR_HIR_FLAG_DECLARES : 0u) |
        (flags & XR_HIR_DEF_MUTABLE ? XR_HIR_FLAG_MUTABLE : 0u);
    for (int i = 0; i < count && healthy(b); ++i) {
        const XrDestructurePattern *element = pattern->as.array.elements[i];
        if (!element || element->type == PATTERN_SKIP) {
            add_child(b, 0);
            continue;
        }
        bool nested = element->type != PATTERN_IDENTIFIER;
        XrHirNodeKind kind = nested ? XR_HIR_NODE_DESTRUCTURE : declares ? XR_HIR_NODE_BIND : XR_HIR_NODE_ASSIGN;
        XrHirId node = open_hidden(b, kind, origin);
        XrHirSpan at = nested ? (XrHirSpan){(uint32_t)element->line, (uint32_t)element->column,
                (uint32_t)element->end_line, (uint32_t)element->end_column} :
            name_span(element->line, element->column, element->as.identifier.name);
        set_span(b, node, at);
        XrHirId place = kind == XR_HIR_NODE_ASSIGN ?
            name_place(b, origin, element->as.identifier.name, at) : 0;
        XrHirId part = open_hidden(b, XR_HIR_NODE_PROJECT, origin);
        node_at(b, part)->data = (uint32_t)i;
        close_node(b, part, held_value(b, origin, holder), 0, 0, 1);
        if (nested) {
            uint32_t mark = children_begin(b);
            add_child(b, part);
            destructure_elements(b, node, element, origin, declares, flags);
            children_end(b, node, mark);
        } else if (declares) {
            close_node(b, node, part, 0, 0, 1);
            XrHirSyntaxId type = type_syntax(b, element->as.identifier.type);
            bind_name(b, node, element->as.identifier.name, origin, at, flags);
            def_at(b, node_at(b, node)->data)->type = type;
        } else {
            close_node(b, node, place, part, 0, 2);
        }
        add_child(b, node);
    }
}

static XrHirId build_destructure(HirBuilder *b, const AstNode *syntax) {
    bool declares = syntax->type == AST_DESTRUCTURE_DECL;
    const XrDestructurePattern *pattern =
        declares ? syntax->as.destructure_decl.pattern : syntax->as.destructure_assign.pattern;
    if (!pattern)
        return poison(b, syntax, XR_HIR_NODE_DESTRUCTURE, XR_HIR_POISON_BAD_SYNTAX, NULL);
    XrHirId node = open_node(b, XR_HIR_NODE_DESTRUCTURE, syntax);
    uint32_t mark = children_begin(b);
    add_child(b, build(b, declares ? syntax->as.destructure_decl.initializer : syntax->as.destructure_assign.value));
    const XrHirSyntaxId type = declares ? type_syntax(b, syntax->as.destructure_decl.type_annotation) : 0;
    node_at(b, node)->data = type;
    destructure_elements(b, node, pattern, syntax, declares,
        declares && !syntax->as.destructure_decl.is_const ? XR_HIR_DEF_MUTABLE : 0);
    return children_end(b, node, mark);
}

/* ---- Patterns ---- */

/* Alternatives of one arm bind the same names, so a repeated name is one
 * definition and not a second one. */
static XrHirId bind_pattern(HirBuilder *b, XrHirId node, const char *name, const AstNode *origin, XrHirSpan range) {
    XrHirTextId text = text_of(b, name);
    uint32_t row = text && text < b->visible_capacity ? b->visible[text] : 0;
    if (b->alternatives && row >= b->alternatives) {
        node_at(b, node)->data = b->shadows[row - 1].definition;
        return node;
    }
    return bind_name(b, node, name, origin, range, 0);
}

static XrHirId build_pattern_atom(HirBuilder *b, const AstNode *syntax) {
    const AstNode *value = syntax->as.pattern_literal.value;
    if (value && value->type == AST_VARIABLE) {
        XrHirId node = open_node(b, XR_HIR_NODE_NAME, syntax);
        map_syntax(b, value, node);
        set_span(b, node, span_of(value));
        const char *name = value->as.variable.name;
        if (is_wanted(b, text_of(b, name)))
            offer_names(b, true); /* a path to a variant can start here */
        return bind_pattern(b, node, name, value, name_span(value->line, value->column, name));
    }
    bool path = value && value->type == AST_MEMBER_ACCESS;
    XrHirId node = open_node(b, path ? XR_HIR_NODE_VARIANT_SHAPE : XR_HIR_NODE_VALUE, syntax);
    node_at(b, node)->flags |= path ? XR_HIR_FLAG_PATH : 0u;
    return close_node(b, node, build(b, value), 0, 0, 1);
}

static XrHirId build_pattern_variant(HirBuilder *b, const AstNode *syntax) {
    const PatternAdtNode *shape = &syntax->as.pattern_adt;
    XrHirId node = open_node(b, XR_HIR_NODE_VARIANT_SHAPE, syntax);
    XrHirId path = build(b, shape->variant);
    uint32_t members = member_rows(b, shape->field_names, shape->field_name_spans, shape->count);
    find_members(b, named_by(b, path), members, shape->count);
    node_at(b, node)->data = members;
    uint32_t mark = children_begin(b);
    add_child(b, path);
    add_children(b, shape->patterns, shape->count);
    return children_end(b, node, mark);
}

static XrHirId build_pattern_group(HirBuilder *b, const AstNode *syntax) {
    XrHirNodeKind kind = syntax->type == AST_PATTERN_MULTI ? XR_HIR_NODE_ALTERNATIVES :
        syntax->type == AST_PATTERN_TUPLE ? XR_HIR_NODE_TUPLE_SHAPE : XR_HIR_NODE_ARRAY_SHAPE;
    AstNode *const *patterns = kind == XR_HIR_NODE_ALTERNATIVES ? syntax->as.pattern_multi.patterns :
        kind == XR_HIR_NODE_TUPLE_SHAPE ? syntax->as.pattern_tuple.patterns : syntax->as.pattern_array.patterns;
    int count = kind == XR_HIR_NODE_ALTERNATIVES ? syntax->as.pattern_multi.count :
        kind == XR_HIR_NODE_TUPLE_SHAPE ? syntax->as.pattern_tuple.count : syntax->as.pattern_array.count;
    XrHirId node = open_node(b, kind, syntax);
    uint32_t mark = children_begin(b), outer = b->alternatives, first = b->shadow_count + 1;
    for (int i = 0; i < count && healthy(b); ++i) {
        if (kind == XR_HIR_NODE_ALTERNATIVES && i && !outer)
            b->alternatives = first;
        add_child(b, build(b, patterns[i]));
    }
    b->alternatives = outer;
    if (kind == XR_HIR_NODE_ARRAY_SHAPE && syntax->as.pattern_array.has_rest) {
        const AstNode *binding = syntax->as.pattern_array.rest_binding;
        const char *name = syntax->as.pattern_array.rest_name;
        node_at(b, node)->flags |= XR_HIR_FLAG_REST;
        XrHirId rest = name ? open_node(b, XR_HIR_NODE_NAME, binding) : 0;
        if (rest) {
            bind_pattern(b, rest, name, binding ? binding : syntax,
                binding ? name_span(binding->line, binding->column, name) : (XrHirSpan){0});
            def_at(b, node_at(b, rest)->data)->flags |= XR_HIR_DEF_REST;
        }
        add_child(b, rest);
    }
    return children_end(b, node, mark);
}

static XrHirId build_pattern_type(HirBuilder *b, const AstNode *syntax) {
    const PatternTypeNode *shape = &syntax->as.pattern_type;
    XrHirId node = open_node(b, XR_HIR_NODE_TYPE_SHAPE, syntax);
    XrHirSyntaxId type = type_syntax(b, shape->type);
    node_at(b, node)->data = type;
    XrHirId name = shape->binding_name ? open_hidden(b, XR_HIR_NODE_NAME, syntax) : 0;
    if (name) {
        const XrHirSpan at = name_span(shape->binding_line, shape->binding_column, shape->binding_name);
        set_span(b, name, at);
        bind_pattern(b, name, shape->binding_name, syntax, at);
    }
    return close_node(b, node, name, 0, 0, 1);
}

static XrHirId build_pattern_range(HirBuilder *b, const AstNode *syntax) {
    XrHirId node = build_pair(b, XR_HIR_NODE_INTERVAL, syntax, syntax->as.pattern_range.start,
        syntax->as.pattern_range.end);
    if (syntax->as.pattern_range.inclusive_end)
        node_at(b, node)->flags |= XR_HIR_FLAG_INCLUSIVE;
    return node;
}

static XrHirId build_match(HirBuilder *b, const AstNode *syntax) {
    const MatchExprNode *match = &syntax->as.match_expr;
    XrHirId node = open_node(b, XR_HIR_NODE_MATCH, syntax);
    uint32_t mark = children_begin(b);
    XrHirId value = build(b, match->expr);
    add_child(b, value);
    for (int i = 0; i < match->arm_count && healthy(b); ++i) {
        const AstNode *syntax_arm = match->arms[i];
        if (!syntax_arm || syntax_arm->type != AST_MATCH_ARM) {
            add_child(b, poison(b, syntax_arm, XR_HIR_NODE_ARM, XR_HIR_POISON_BAD_SYNTAX, NULL));
            continue;
        }
        uint32_t scope = scope_begin(b);
        XrHirId arm = open_node(b, XR_HIR_NODE_ARM, syntax_arm);
        b->whole = value;
        XrHirId pattern = build(b, syntax_arm->as.match_arm.pattern);
        b->whole = 0;
        XrHirId guard = build(b, syntax_arm->as.match_arm.guard);
        add_child(b, close_node(b, arm, pattern, guard, build(b, syntax_arm->as.match_arm.body), 3));
        scope_end(b, scope);
    }
    return children_end(b, node, mark);
}

/* ---- Blocks and control flow ---- */

static XrHirId build_block(HirBuilder *b, const AstNode *syntax) {
    XrHirId node = open_node(b, XR_HIR_NODE_BLOCK, syntax);
    uint32_t scope = scope_begin(b), mark = children_begin(b);
    AstNode *const *statements = syntax->as.block.statements;
    int count = syntax->as.block.count;
    /* A function has no members, so these definitions are consecutive. */
    XrHirDefId next = row_count(b, XR_HIR_TABLE_DEFINITIONS);
    for (int i = 0; i < count && healthy(b); ++i)
        if (statements[i] && statements[i]->type == AST_FUNCTION_DECL)
            bind_local(b, declare_item(b, statements[i], b->function));
    for (int i = 0; i < count && healthy(b); ++i) {
        if (statements[i] && statements[i]->type == AST_FUNCTION_DECL) {
            ++next;
            XR_DCHECK(def_at(b, next)->origin == statements[i]->node_id, "a block declares its functions in order");
            XrHirId declare = open_hidden(b, XR_HIR_NODE_DECLARE, statements[i]);
            add_child(b, close_node(b, declare, build_function(b, statements[i], next), 0, 0, 1));
        } else {
            add_child(b, build(b, statements[i]));
        }
    }
    children_end(b, node, mark);
    scope_end(b, scope);
    return node;
}

static XrHirId build_if(HirBuilder *b, const AstNode *syntax) {
    XrHirId node = open_node(b, XR_HIR_NODE_IF, syntax);
    XrHirId condition = build(b, syntax->as.if_stmt.condition);
    XrHirId chosen = build(b, syntax->as.if_stmt.then_branch);
    return close_node(b, node, condition, chosen, build(b, syntax->as.if_stmt.else_branch), 3);
}

static XrHirId build_loop_body(HirBuilder *b, XrHirId node, XrHirTextId label, const AstNode *body) {
    HirLoop loop = {b->loop, label, node};
    b->loop = &loop;
    XrHirId result = build(b, body);
    b->loop = loop.parent;
    return result;
}

static XrHirId build_loop(HirBuilder *b, const AstNode *syntax) {
    bool counted = syntax->type == AST_FOR_STMT;
    const ForStmtNode *loop = &syntax->as.for_stmt;
    const AstNode *initializer = counted ? loop->initializer : NULL;
    uint32_t scope = scope_begin(b), mark = children_begin(b);
    XrHirId outer = initializer ? open_node(b, XR_HIR_NODE_BLOCK, syntax) : 0;
    if (outer) {
        node_at(b, outer)->flags |= XR_HIR_FLAG_COUNTED;
        add_child(b, build(b, initializer));
        for (uint32_t s = scope; s < b->shadow_count; ++s)
            def_at(b, b->shadows[s].definition)->flags |= XR_HIR_DEF_LOOP_HEAD;
    }
    XrHirId node = outer ? open_hidden(b, XR_HIR_NODE_LOOP, syntax) : open_node(b, XR_HIR_NODE_LOOP, syntax);
    XrHirTextId label = text_of(b, counted ? loop->label : syntax->as.while_stmt.label);
    node_at(b, node)->data = label;
    node_at(b, node)->flags |= counted ? XR_HIR_FLAG_COUNTED : 0u;
    XrHirId condition = build(b, counted ? loop->condition : syntax->as.while_stmt.condition);
    XrHirId body = build_loop_body(b, node, label, counted ? loop->body : syntax->as.while_stmt.body);
    close_node(b, node, condition, body, counted ? build(b, loop->increment) : 0, 3);
    if (outer) {
        add_child(b, node);
        children_end(b, outer, mark);
    }
    scope_end(b, scope);
    return outer ? outer : node;
}

static XrHirId loop_name(HirBuilder *b, const AstNode *syntax, const char *name, XrNameSpan at, XrHirSyntaxId type) {
    if (!name || text_is(name, "_"))
        return 0;
    XrHirId node = open_hidden(b, XR_HIR_NODE_BIND, syntax);
    close_node(b, node, 0, 0, 0, 1);
    bind_name(b, node, name, syntax, name_span(at.line, at.column, name), 0);
    def_at(b, node_at(b, node)->data)->type = type;
    return node;
}

static XrHirId build_for_in(HirBuilder *b, const AstNode *syntax) {
    const ForInStmtNode *loop = &syntax->as.for_in_stmt;
    XrHirId node = open_node(b, XR_HIR_NODE_FOR_IN, syntax);
    XrHirTextId label = text_of(b, loop->label);
    node_at(b, node)->data = label;
    node_at(b, node)->flags |= (loop->is_tuple_head ? XR_HIR_FLAG_TUPLE_HEAD : 0u) |
        (loop->is_keyvalue ? XR_HIR_FLAG_PAIR : 0u) | (loop->item_type ? XR_HIR_FLAG_TYPED : 0u);
    uint32_t keyword = member_row(b, NULL, loop->keyword_span);
    node_at(b, node)->member = keyword;
    XrHirId collection = build(b, loop->collection);
    uint32_t scope = scope_begin(b), mark = children_begin(b);
    XrHirSyntaxId type = type_syntax(b, loop->item_type);
    b->whole = collection;
    XrHirId first = loop_name(b, syntax, loop->item_name, loop->item_span, type);
    XrHirId second = loop->is_keyvalue ? loop_name(b, syntax, loop->value_name, loop->value_span, 0) : 0;
    b->whole = 0;
    XrHirId body = build_loop_body(b, node, label, loop->body);
    scope_end(b, scope);
    XrHirId children[] = {first, second, collection, body};
    for (uint32_t i = 0; i < 4; ++i)
        add_child(b, children[i]);
    return children_end(b, node, mark);
}

static XrHirId build_exit(HirBuilder *b, const AstNode *syntax) {
    bool leaves = syntax->type == AST_BREAK_STMT;
    const char *name = leaves ? syntax->as.break_stmt.label : syntax->as.continue_stmt.label;
    XrHirTextId label = text_of(b, name);
    XrHirNodeKind kind = leaves ? XR_HIR_NODE_BREAK : XR_HIR_NODE_CONTINUE;
    const HirLoop *loop = b->loop;
    while (loop && label && loop->label != label)
        loop = loop->parent;
    if (!loop)
        return poison(b, syntax, kind, XR_HIR_POISON_UNKNOWN_LOOP, name);
    XrHirId node = open_node(b, kind, syntax);
    node_at(b, node)->data = loop->node;
    return node;
}

static XrHirId build_handle(HirBuilder *b, const AstNode *syntax) {
    const TryCatchNode *handled = &syntax->as.try_catch;
    XrHirId node = open_node(b, XR_HIR_NODE_HANDLE, syntax);
    uint32_t mark = children_begin(b);
    add_child(b, build(b, handled->try_body));
    for (int i = 0; i < handled->catch_count && healthy(b); ++i) {
        const XrCatchClause *clause = handled->catch_clauses[i];
        if (!clause) {
            add_child(b, 0);
            continue;
        }
        uint32_t scope = scope_begin(b);
        XrHirId arm = open_hidden(b, XR_HIR_NODE_CATCH, clause->body);
        XrHirSyntaxId type = type_syntax(b, clause->type);
        node_at(b, arm)->data = type;
        node_at(b, arm)->flags |= clause->forbidden_header ? XR_HIR_FLAG_FORBIDDEN : 0u;
        mark_place(b, arm, NULL, (XrNameSpan){.line = clause->var_line, .column = clause->var_column});
        XrHirId head = 0;
        if (clause->pattern) {
            head = build(b, clause->pattern);
        } else if (clause->var_name) {
            head = open_hidden(b, XR_HIR_NODE_BIND, clause->body);
            close_node(b, head, 0, 0, 0, 1);
            bind_name(b, head, clause->var_name, clause->body,
                name_span(clause->var_line, clause->var_column, clause->var_name), 0);
            def_at(b, node_at(b, head)->data)->type = type;
        }
        add_child(b, close_node(b, arm, head, build(b, clause->body), 0, 2));
        scope_end(b, scope);
    }
    return children_end(b, node, mark);
}

static XrHirId build_select(HirBuilder *b, const AstNode *syntax) {
    const SelectStmtNode *select = &syntax->as.select_stmt;
    XrHirId node = open_node(b, XR_HIR_NODE_SELECT, syntax);
    uint32_t mark = children_begin(b);
    for (int i = 0; i < select->case_count && healthy(b); ++i) {
        const AstNode *syntax_arm = select->cases[i];
        if (!syntax_arm || syntax_arm->type != AST_SELECT_CASE) {
            add_child(b, poison(b, syntax_arm, XR_HIR_NODE_SELECT_ARM, XR_HIR_POISON_BAD_SYNTAX, NULL));
            continue;
        }
        const SelectCaseNode *arm = &syntax_arm->as.select_case;
        XrHirId row = open_node(b, XR_HIR_NODE_SELECT_ARM, syntax_arm);
        node_at(b, row)->data = arm->kind;
        XrHirId channel = build(b, arm->channel), value = build(b, arm->value);
        uint32_t scope = scope_begin(b), inner = children_begin(b);
        XrHirId name = loop_name(b, syntax_arm, arm->var_name, arm->var_span, 0);
        XrHirId children[] = {channel, value, name, build(b, arm->body)};
        scope_end(b, scope);
        for (uint32_t c = 0; c < 4; ++c)
            add_child(b, children[c]);
        add_child(b, children_end(b, row, inner));
    }
    return children_end(b, node, mark);
}

static XrHirId build_provide(HirBuilder *b, const AstNode *syntax) {
    const ProvideBlockNode *provide = &syntax->as.provide_block;
    XrHirId node = open_node(b, XR_HIR_NODE_PROVIDE, syntax);
    uint32_t mark = children_begin(b);
    add_child(b, 0);
    for (int i = 0; i < provide->count && healthy(b); ++i) {
        add_child(b, build(b, provide->bindings[i].key));
        add_child(b, build(b, provide->bindings[i].value));
    }
    XrHirId body = build(b, provide->body);
    if (healthy(b))
        b->pending[mark] = body;
    return children_end(b, node, mark);
}

static XrHirId build_wrapped(HirBuilder *b, XrHirNodeKind kind, const AstNode *syntax, const AstNode *body) {
    XrHirId node = open_node(b, kind, syntax);
    return close_node(b, node, build(b, body), 0, 0, 1);
}

static XrHirId build_return(HirBuilder *b, const AstNode *syntax) {
    XrHirId node = open_node(b, XR_HIR_NODE_RETURN, syntax);
    uint32_t mark = children_begin(b);
    add_children(b, syntax->as.return_stmt.values, syntax->as.return_stmt.value_count);
    return children_end(b, node, mark);
}

static XrHirId build_closure(HirBuilder *b, const AstNode *syntax) {
    XrHirId node = open_node(b, XR_HIR_NODE_CLOSURE, syntax);
    XrHirDefId definition = declare_item(b, syntax, b->function);
    node_at(b, node)->data = definition;
    return close_node(b, node, build_function(b, syntax, definition), 0, 0, 1);
}

/* ---- Dispatch ---- */

static XrHirId build_statement(HirBuilder *b, const AstNode *syntax) {
    switch (syntax->type) {
    case AST_BLOCK: return build_block(b, syntax);
    case AST_EXPR_STMT: return build_unary(b, XR_HIR_NODE_EVALUATE, syntax, syntax->as.expr_stmt);
    case AST_DISCARD_STMT: return build_unary(b, XR_HIR_NODE_DISCARD, syntax, syntax->as.expr_stmt);
    case AST_VAR_DECL: case AST_CONST_DECL: return build_binding(b, syntax);
    case AST_DESTRUCTURE_DECL: case AST_DESTRUCTURE_ASSIGN: return build_destructure(b, syntax);
    case AST_IF_STMT: return build_if(b, syntax);
    case AST_WHILE_STMT: case AST_FOR_STMT: return build_loop(b, syntax);
    case AST_FOR_IN_STMT: return build_for_in(b, syntax);
    case AST_BREAK_STMT: case AST_CONTINUE_STMT: return build_exit(b, syntax);
    case AST_RETURN_STMT: return build_return(b, syntax);
    case AST_THROW_STMT: return build_unary(b, XR_HIR_NODE_THROW, syntax, syntax->as.throw_stmt.expression);
    case AST_YIELD_STMT:
        def_at(b, b->function)->flags |= XR_HIR_DEF_GENERATOR;
        return build_unary(b, XR_HIR_NODE_YIELD, syntax, syntax->as.yield_stmt.value);
    case AST_DEFER_STMT: return build_wrapped(b, XR_HIR_NODE_DEFER, syntax, syntax->as.defer_stmt.body);
    case AST_TRY_CATCH: return build_handle(b, syntax);
    case AST_SELECT_STMT: return build_select(b, syntax);
    case AST_PROVIDE_BLOCK: return build_provide(b, syntax);
    case AST_SCOPE_BLOCK: {
        XrHirId node = build_wrapped(b, XR_HIR_NODE_TASK_SCOPE, syntax, syntax->as.scope_block.body);
        node_at(b, node)->data = syntax->as.scope_block.scope_mode;
        if (syntax->as.scope_block.scope_mode == XR_SOURCE_SCOPE_ISOLATED)
            (void)find_ambient(b, text_of(b, "TaskFailures"), true);
        return node;
    }
    case AST_FUNCTION_DECL: case AST_CLASS_DECL: case AST_STRUCT_DECL: case AST_UNION_DECL: case AST_ENUM_DECL:
    case AST_INTERFACE_DECL: case AST_TYPE_ALIAS: {
        XrHirId node = open_hidden(b, XR_HIR_NODE_DECLARE, syntax);
        XrHirDefId definition = declare_item(b, syntax, b->function);
        bind_local(b, definition);
        return close_node(b, node, build_item(b, syntax, definition), 0, 0, 1);
    }
    case AST_IMPORT_STMT: case AST_EXPORT_STMT: case AST_GLOBAL_ASM: return build_item(b, syntax, 0);
    case AST_PATTERN_LITERAL: return build_pattern_atom(b, syntax);
    case AST_PATTERN_RANGE: return build_pattern_range(b, syntax);
    case AST_PATTERN_WILDCARD: return open_node(b, XR_HIR_NODE_ANY, syntax);
    case AST_PATTERN_MULTI: case AST_PATTERN_TUPLE: case AST_PATTERN_ARRAY: return build_pattern_group(b, syntax);
    case AST_PATTERN_ADT: return build_pattern_variant(b, syntax);
    case AST_PATTERN_TYPE: return build_pattern_type(b, syntax);
    default: return poison(b, syntax, XR_HIR_NODE_POISON, XR_HIR_POISON_BAD_SYNTAX, NULL);
    }
}

static XrHirId build_expression(HirBuilder *b, const AstNode *syntax) {
    if (is_binary(syntax->type))
        return build_binary(b, syntax);
    if (is_chain_link(syntax))
        return build_chain(b, syntax);
    switch (syntax->type) {
    case AST_LITERAL_INT: case AST_LITERAL_FLOAT: case AST_LITERAL_DURATION: case AST_LITERAL_STRING:
    case AST_LITERAL_RUNE: case AST_LITERAL_REGEX: case AST_LITERAL_NULL: case AST_LITERAL_TRUE:
    case AST_LITERAL_FALSE: case AST_FIXED_BYTES_LITERAL: return build_literal(b, syntax);
    case AST_TEMPLATE_STRING: return build_template(b, syntax);
    case AST_UNARY_NEG:
        if (syntax->as.unary.operand->type == AST_LITERAL_DURATION)
            return build_duration(b, syntax, &syntax->as.unary.operand->as.literal, true);
        return build_unary(b, XR_HIR_NODE_UNARY, syntax, syntax->as.unary.operand);
    case AST_UNARY_NOT: case AST_UNARY_BNOT:
        return build_unary(b, XR_HIR_NODE_UNARY, syntax, syntax->as.unary.operand);
    case AST_FORCE_UNWRAP: return build_unary(b, XR_HIR_NODE_OPTIONAL_FORCE, syntax, syntax->as.unary.operand);
    case AST_COPY_EXPR: return build_unary(b, XR_HIR_NODE_COPY, syntax, syntax->as.unary.operand);
    case AST_MOVE_EXPR: return build_unary(b, XR_HIR_NODE_MOVE, syntax, syntax->as.move_expr.expr);
    case AST_SPREAD_EXPR: return build_unary(b, XR_HIR_NODE_SPREAD, syntax, syntax->as.spread_expr.expr);
    case AST_UNSAFE_EXPR: return build_wrapped(b, XR_HIR_NODE_UNSAFE, syntax, syntax->as.unsafe_expr.operand);
    case AST_COMPTIME_EXPR: return build_wrapped(b, XR_HIR_NODE_COMPTIME, syntax, syntax->as.comptime_expr.expr);
    case AST_CHANNEL_NEW: return build_unary(b, XR_HIR_NODE_CHANNEL, syntax, syntax->as.channel_new.buffer_size);
    case AST_NULLISH_COALESCE:
        return build_pair(b, XR_HIR_NODE_OPTIONAL_ELSE, syntax, syntax->as.binary.left, syntax->as.binary.right);
    case AST_TERNARY: return build_conditional(b, syntax);
    case AST_RANGE: return build_range(b, syntax);
    case AST_AS_EXPR: case AST_IS_EXPR: return build_typed(b, syntax);
    case AST_TRY_EXPR: return build_try(b, syntax);
    case AST_VARIABLE: return build_variable(b, syntax);
    case AST_THIS_EXPR: return build_this(b, syntax);
    case AST_MEMBER_ACCESS: return build_member(b, syntax);
    case AST_INDEX_GET:
        return build_pair(b, XR_HIR_NODE_INDEX, syntax, syntax->as.index_get.array, syntax->as.index_get.index);
    case AST_SLICE_EXPR: return build_slice(b, syntax);
    case AST_CALL_EXPR: return build_call(b, syntax);
    case AST_NEW_EXPR: return build_new(b, syntax);
    case AST_SUPER_CALL: return build_super(b, syntax);
    case AST_FUNCTION_REF: return build_specialize(b, syntax);
    case AST_FUNCTION_EXPR: return build_closure(b, syntax);
    case AST_ARRAY_LITERAL: case AST_TUPLE_LITERAL: return build_elements(b, syntax);
    case AST_MAP_LITERAL: return build_map(b, syntax);
    case AST_STRUCT_LITERAL: case AST_ENUM_CONSTRUCT: return build_fields(b, syntax);
    case AST_ASSIGNMENT: case AST_MEMBER_SET: case AST_INDEX_SET: return build_assign(b, syntax);
    case AST_COMPOUND_ASSIGNMENT: case AST_INC: case AST_DEC: return build_update(b, syntax);
    case AST_MATCH_EXPR: return build_match(b, syntax);
    case AST_GO_EXPR: return build_go(b, syntax);
    case AST_AWAIT_EXPR: return build_await(b, syntax);
    default: return build_statement(b, syntax);
    }
}

/* Parentheses leave no node; they share the node of what they hold. */
static XrHirId build(HirBuilder *b, const AstNode *syntax) {
    const AstNode *inner = syntax;
    while (inner && inner->type == AST_GROUPING)
        inner = inner->as.grouping;
    if (!inner || !healthy(b))
        return 0;
    if (++b->depth > HIR_DEPTH_LIMIT)
        fail(b, XR_COMPILE_RESOURCE_OVERFLOW);
    XrHirId node = healthy(b) ? build_expression(b, inner) : 0;
    --b->depth;
    for (const AstNode *group = syntax; group != inner; group = group->as.grouping)
        map_syntax(b, group, node);
    return node;
}
