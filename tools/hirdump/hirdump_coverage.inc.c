/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * hirdump_coverage.inc.c - Every syntax node has a fitting tree node
 */

/* Kinds a syntax node may become, stated apart from the builder. A name in a
 * pattern binds, and a member path in a pattern is a variant test. */
typedef struct DumpKinds {
    uint32_t kinds[4];
} DumpKinds;
#define FITS(...) (DumpKinds){{__VA_ARGS__}}

static DumpKinds fitting_expression(AstNodeType type) {
    switch (type) {
    case AST_LITERAL_INT: return FITS(XR_HIR_NODE_INT);
    case AST_LITERAL_FLOAT: return FITS(XR_HIR_NODE_FLOAT);
    case AST_LITERAL_DURATION: return FITS(XR_HIR_NODE_DURATION);
    case AST_LITERAL_STRING: return FITS(XR_HIR_NODE_STRING);
    case AST_LITERAL_RUNE: return FITS(XR_HIR_NODE_RUNE);
    case AST_LITERAL_REGEX: return FITS(XR_HIR_NODE_REGEX);
    case AST_LITERAL_NULL: return FITS(XR_HIR_NODE_NULL);
    case AST_LITERAL_TRUE: case AST_LITERAL_FALSE: return FITS(XR_HIR_NODE_BOOL);
    case AST_FIXED_BYTES_LITERAL: return FITS(XR_HIR_NODE_BYTES);
    case AST_TEMPLATE_STRING: return FITS(XR_HIR_NODE_CONCAT);
    case AST_BINARY_AND: case AST_BINARY_OR: return FITS(XR_HIR_NODE_LOGICAL);
    case AST_NULLISH_COALESCE: return FITS(XR_HIR_NODE_OPTIONAL_ELSE);
    case AST_UNARY_NEG: case AST_UNARY_NOT: case AST_UNARY_BNOT: return FITS(XR_HIR_NODE_UNARY);
    case AST_COPY_EXPR: return FITS(XR_HIR_NODE_COPY);
    case AST_MOVE_EXPR: return FITS(XR_HIR_NODE_MOVE);
    case AST_FORCE_UNWRAP: return FITS(XR_HIR_NODE_OPTIONAL_FORCE);
    case AST_TERNARY: return FITS(XR_HIR_NODE_CONDITIONAL);
    case AST_RANGE: return FITS(XR_HIR_NODE_RANGE);
    case AST_AS_EXPR: return FITS(XR_HIR_NODE_CAST);
    case AST_IS_EXPR: return FITS(XR_HIR_NODE_TYPE_TEST);
    case AST_TRY_EXPR: return FITS(XR_HIR_NODE_TRY);
    case AST_COMPTIME_EXPR: return FITS(XR_HIR_NODE_COMPTIME);
    case AST_UNSAFE_EXPR: return FITS(XR_HIR_NODE_UNSAFE);
    case AST_SPREAD_EXPR: return FITS(XR_HIR_NODE_SPREAD);
    case AST_VARIABLE: return FITS(XR_HIR_NODE_REFERENCE, XR_HIR_NODE_NAME);
    case AST_THIS_EXPR: return FITS(XR_HIR_NODE_THIS);
    case AST_MEMBER_ACCESS: return FITS(XR_HIR_NODE_FIELD, XR_HIR_NODE_REFERENCE);
    case AST_INDEX_GET: return FITS(XR_HIR_NODE_INDEX);
    case AST_SLICE_EXPR: return FITS(XR_HIR_NODE_SLICE);
    case AST_OPTIONAL_CHAIN:
        return FITS(XR_HIR_NODE_OPTIONAL_SCOPE, XR_HIR_NODE_FIELD, XR_HIR_NODE_INDEX, XR_HIR_NODE_CALL);
    case AST_CALL_EXPR: return FITS(XR_HIR_NODE_CALL, XR_HIR_NODE_OPTIONAL_SCOPE);
    case AST_NEW_EXPR: return FITS(XR_HIR_NODE_CALL, XR_HIR_NODE_TYPE_NAME);
    case AST_SUPER_CALL: return FITS(XR_HIR_NODE_CALL);
    case AST_FUNCTION_REF: return FITS(XR_HIR_NODE_SPECIALIZE);
    case AST_FUNCTION_EXPR: return FITS(XR_HIR_NODE_CLOSURE);
    case AST_ARRAY_LITERAL: return FITS(XR_HIR_NODE_ARRAY, XR_HIR_NODE_ARRAY_REPEAT);
    case AST_TUPLE_LITERAL: return FITS(XR_HIR_NODE_TUPLE);
    case AST_MAP_LITERAL: return FITS(XR_HIR_NODE_MAP);
    case AST_STRUCT_LITERAL: return FITS(XR_HIR_NODE_AGGREGATE);
    case AST_ENUM_CONSTRUCT: return FITS(XR_HIR_NODE_VARIANT);
    case AST_ASSIGNMENT: case AST_MEMBER_SET: case AST_INDEX_SET: return FITS(XR_HIR_NODE_ASSIGN);
    case AST_COMPOUND_ASSIGNMENT: case AST_INC: case AST_DEC: return FITS(XR_HIR_NODE_UPDATE);
    case AST_MATCH_EXPR: return FITS(XR_HIR_NODE_MATCH);
    case AST_GO_EXPR: return FITS(XR_HIR_NODE_GO);
    case AST_AWAIT_EXPR: return FITS(XR_HIR_NODE_AWAIT);
    case AST_CHANNEL_NEW: return FITS(XR_HIR_NODE_CHANNEL);
    default:
        return type >= AST_BINARY_ADD && type <= AST_BINARY_OR ? FITS(XR_HIR_NODE_BINARY) : FITS(XR_HIR_NODE_POISON);
    }
}

static DumpKinds fitting_statement(AstNodeType type) {
    switch (type) {
    case AST_PROGRAM: return FITS(XR_HIR_NODE_MODULE);
    case AST_BLOCK: return FITS(XR_HIR_NODE_BLOCK);
    case AST_EXPR_STMT: return FITS(XR_HIR_NODE_EVALUATE);
    case AST_DISCARD_STMT: return FITS(XR_HIR_NODE_DISCARD);
    case AST_VAR_DECL: case AST_CONST_DECL: return FITS(XR_HIR_NODE_BIND);
    case AST_DESTRUCTURE_DECL: case AST_DESTRUCTURE_ASSIGN: return FITS(XR_HIR_NODE_DESTRUCTURE);
    case AST_IF_STMT: return FITS(XR_HIR_NODE_IF);
    case AST_WHILE_STMT: return FITS(XR_HIR_NODE_LOOP);
    case AST_FOR_STMT: return FITS(XR_HIR_NODE_LOOP, XR_HIR_NODE_BLOCK);
    case AST_FOR_IN_STMT: return FITS(XR_HIR_NODE_FOR_IN);
    case AST_BREAK_STMT: return FITS(XR_HIR_NODE_BREAK);
    case AST_CONTINUE_STMT: return FITS(XR_HIR_NODE_CONTINUE);
    case AST_RETURN_STMT: return FITS(XR_HIR_NODE_RETURN);
    case AST_THROW_STMT: return FITS(XR_HIR_NODE_THROW);
    case AST_YIELD_STMT: return FITS(XR_HIR_NODE_YIELD);
    case AST_DEFER_STMT: return FITS(XR_HIR_NODE_DEFER);
    case AST_TRY_CATCH: return FITS(XR_HIR_NODE_HANDLE);
    case AST_SELECT_STMT: return FITS(XR_HIR_NODE_SELECT);
    case AST_SELECT_CASE: return FITS(XR_HIR_NODE_SELECT_ARM);
    case AST_PROVIDE_BLOCK: return FITS(XR_HIR_NODE_PROVIDE);
    case AST_SCOPE_BLOCK: return FITS(XR_HIR_NODE_TASK_SCOPE);
    case AST_FUNCTION_DECL: case AST_METHOD_DECL: case AST_INTERFACE_METHOD: return FITS(XR_HIR_NODE_FUNCTION);
    case AST_CLASS_DECL: case AST_STRUCT_DECL: case AST_UNION_DECL: case AST_ENUM_DECL: case AST_INTERFACE_DECL:
    case AST_TYPE_ALIAS: return FITS(XR_HIR_NODE_TYPE);
    case AST_FIELD_DECL: case AST_ENUM_MEMBER: return FITS(XR_HIR_NODE_MEMBER);
    case AST_IMPORT_STMT: return FITS(XR_HIR_NODE_IMPORT);
    case AST_EXPORT_STMT: return FITS(XR_HIR_NODE_EXPORT);
    case AST_GLOBAL_ASM: return FITS(XR_HIR_NODE_ASSEMBLY);
    case AST_MATCH_ARM: return FITS(XR_HIR_NODE_ARM);
    case AST_PATTERN_LITERAL: return FITS(XR_HIR_NODE_NAME, XR_HIR_NODE_VALUE, XR_HIR_NODE_VARIANT_SHAPE);
    case AST_PATTERN_RANGE: return FITS(XR_HIR_NODE_INTERVAL);
    case AST_PATTERN_WILDCARD: return FITS(XR_HIR_NODE_ANY);
    case AST_PATTERN_MULTI: return FITS(XR_HIR_NODE_ALTERNATIVES);
    case AST_PATTERN_TUPLE: return FITS(XR_HIR_NODE_TUPLE_SHAPE);
    case AST_PATTERN_ARRAY: return FITS(XR_HIR_NODE_ARRAY_SHAPE);
    case AST_PATTERN_ADT: return FITS(XR_HIR_NODE_VARIANT_SHAPE);
    case AST_PATTERN_TYPE: return FITS(XR_HIR_NODE_TYPE_SHAPE);
    default: return FITS(XR_HIR_NODE_POISON);
    }
}

static bool kind_fits(DumpKinds fitting, uint32_t kind) {
    for (size_t i = 0; i < sizeof(fitting.kinds) / sizeof(*fitting.kinds); ++i)
        if (fitting.kinds[i] && fitting.kinds[i] == kind)
            return true;
    return false;
}

/* `?.(` adds no node of its own: the callee it guards stands for it. */
static bool shares_a_node(const AstNode *syntax) {
    return syntax->type == AST_GROUPING ||
        (syntax->type == AST_OPTIONAL_CHAIN && syntax->as.optional_chain.chain_type == 3);
}

static bool walk_syntax(AstNode *syntax, void *owner) {
    DumpProgram *program = owner;
    if (!syntax)
        return true;
    DumpTotals *totals = program->totals;
    XrHirId node = xr_hir_tree_node_of(program->view, syntax->node_id);
    uint32_t kind = node ? program->view->nodes[node - 1].kind : XR_HIR_NODE_KIND_COUNT;
    DumpKinds fitting = fitting_expression(syntax->type);
    if (syntax->type == AST_UNARY_NEG && syntax->as.unary.operand->type == AST_LITERAL_DURATION)
        fitting = FITS(XR_HIR_NODE_DURATION);
    bool shared = shares_a_node(syntax);
    bool expression = shared || fitting.kinds[0] != XR_HIR_NODE_POISON;
    bool fits = shared ? node != 0 : kind_fits(expression ? fitting : fitting_statement(syntax->type), kind);
    bool poisoned = kind == XR_HIR_NODE_POISON;
    ++totals->syntax;
    totals->expressions += expression;
    totals->covered += expression && (fits || poisoned);
    totals->poisoned += poisoned;
    if (!fits && !poisoned && ++totals->gaps <= DUMP_EXAMPLE_LIMIT)
        printf("%s: gap: %s at %s:%d:%d has %s\n", program->path, xr_ast_typename(syntax->type),
            program->modules[program->module].name, syntax->line, syntax->column,
            node ? xr_hir_node_kind_name(kind) : "no node");
    return xr_ast_for_each_child(syntax, walk_syntax, owner);
}

static void check_coverage(DumpProgram *program) {
    for (program->module = 0; program->module < program->view->module_count; ++program->module)
        if (!walk_syntax((AstNode *)program->modules[program->module].program, program)) {
            ++program->totals->malformed;
            printf("%s: the syntax walk stopped in %s\n", program->path, program->modules[program->module].name);
        }
}

/* Two siblings cover separate stretches of source, so any token of the first
 * comes before any token of the second. A node without syntax of its own
 * borrows a place, and these kinds list their children in another order: a
 * loop ends with its step, a send evaluates its channel before its value, and
 * a function or provide block begins with its body. */
static bool in_source_order(const XrHirTreeView *view, const XrHirNode *node) {
    if (node->kind == XR_HIR_NODE_LOOP || node->kind == XR_HIR_NODE_SELECT_ARM ||
        node->kind == XR_HIR_NODE_FUNCTION || node->kind == XR_HIR_NODE_PROVIDE)
        return true;
    const XrHirSpan *last = NULL;
    for (uint32_t c = 0; c < node->count; ++c) {
        XrHirId child = view->links[node->first + c];
        if (!child || view->nodes[child - 1].flags & XR_HIR_FLAG_SYNTHESIZED || !view->spans[child - 1].line)
            continue;
        const XrHirSpan *span = &view->spans[child - 1];
        if (last && (span->line < last->line || (span->line == last->line && span->column && last->column &&
                                                    span->column < last->column)))
            return false;
        last = span;
    }
    return true;
}

/* A subtree has consecutive ids, so its last node has the greatest one. */
static XrHirId last_inside(const XrHirTreeView *view, XrHirId id) {
    for (XrHirId next = id; next; id = next ? next : id) {
        const XrHirNode *node = &view->nodes[id - 1];
        next = 0;
        for (uint32_t c = 0; c < node->count; ++c)
            if (view->links[node->first + c] > next)
                next = view->links[node->first + c];
    }
    return id;
}

/* The place of an operator node is its operator, which must be what the source
 * has there. The parser counts columns inside a template from the start of the
 * inserted expression, so there only the line can be compared. */
static void check_operators(DumpProgram *program, uint32_t m) {
    const XrHirTreeView *view = program->view;
    const char *text = program->alone ? NULL : program->graph->specs[m].source_text;
    size_t lines = 1, *starts = NULL;
    for (const char *at = text; at && *at; ++at)
        lines += *at == '\n';
    if (!text)
        return;
    if (xr_compile_resources_calloc(program->resources, lines + 1, sizeof(*starts), (void **)&starts) !=
        XR_COMPILE_RESOURCE_OK) {
        ++program->totals->malformed;
        return;
    }
    size_t length = 0, line = 1;
    for (; text[length]; ++length)
        if (text[length] == '\n')
            starts[line++] = length + 1;
    const XrHirModule *module = &view->modules[m];
    XrHirId template_end = 0;
    for (uint32_t i = module->first_node - 1; i < module->first_node + module->node_count - 1; ++i) {
        const XrHirNode *node = &view->nodes[i];
        const XrHirSpan *span = &view->spans[i];
        if (node->kind == XR_HIR_NODE_CONCAT && i >= template_end)
            template_end = last_inside(view, i + 1);
        bool operates = node->kind == XR_HIR_NODE_BINARY || node->kind == XR_HIR_NODE_LOGICAL ||
            node->kind == XR_HIR_NODE_UNARY;
        if (!operates || node->flags & XR_HIR_FLAG_SYNTHESIZED || !span->line || !span->column || span->line > lines)
            continue;
        const char *spelling = xr_hir_operator_name(node->data);
        size_t at = starts[span->line - 1] + span->column - 1;
        ++program->totals->operators;
        const char *found = i < template_end ? strstr(text + starts[span->line - 1], spelling) : NULL;
        bool written = found ? !memchr(text + starts[span->line - 1], '\n',
                                   (size_t)(found - text) - starts[span->line - 1]) :
            at < length && !strncmp(text + at, spelling, strlen(spelling));
        if (!written &&
            ++program->totals->misread <= DUMP_EXAMPLE_LIMIT)
            printf("%s: %s at %s:%u:%u is not what the source has\n", program->path, spelling,
                program->modules[m].name, span->line, span->column);
    }
    xr_compile_resources_free(starts);
}

/* The nodes under two children of one node do not mix, and all of them come
 * after that node. */
static uint32_t count_mixed(DumpProgram *program) {
    const XrHirTreeView *view = program->view;
    uint32_t *last = NULL, mixed = 0;
    if (xr_compile_resources_calloc(program->resources, view->node_count + (size_t)1, sizeof(*last), (void **)&last) !=
        XR_COMPILE_RESOURCE_OK)
        return 1;
    for (uint32_t id = view->node_count; id; --id) {
        const XrHirNode *node = &view->nodes[id - 1];
        last[id] = id;
        for (uint32_t c = 0, before = 0; node->kind != XR_HIR_NODE_CONVERT && c < node->count; ++c) {
            XrHirId child = view->links[node->first + c];
            while (child && view->nodes[child - 1].kind == XR_HIR_NODE_CONVERT)
                child = view->links[view->nodes[child - 1].first];
            if (!child)
                continue;
            mixed += child <= id || (before && child <= last[before] && last[child] >= before);
            last[id] = last[child] > last[id] ? last[child] : last[id];
            before = child;
        }
    }
    xr_compile_resources_free(last);
    return mixed;
}

/* Each node has one parent, module roots have none, and children come from the
 * same module, except for the conversions between them. A name that `data`
 * holds must exist. */
static void check_structure(DumpProgram *program) {
    const XrHirTreeView *view = program->view;
    uint8_t *parents = NULL;
    if (xr_compile_resources_calloc(program->resources, view->node_count + (size_t)1, 1, (void **)&parents) !=
        XR_COMPILE_RESOURCE_OK) {
        ++program->totals->malformed;
        return;
    }
    uint32_t wrong = 0;
    for (uint32_t m = 0; m < view->module_count; ++m) {
        const XrHirModule *module = &view->modules[m];
        ++parents[module->root];
        check_operators(program, m);
        for (uint32_t i = module->first_node; i < module->first_node + module->node_count; ++i) {
            const XrHirNode *node = &view->nodes[i - 1];
            for (uint32_t c = 0; c < node->count; ++c) {
                XrHirId child = view->links[node->first + c];
                /* A conversion stands after all modules, over a node of this one. */
                for (; child && view->nodes[child - 1].kind == XR_HIR_NODE_CONVERT;
                     child = view->links[view->nodes[child - 1].first])
                    ++parents[child];
                bool inside = child >= module->first_node && child < module->first_node + module->node_count;
                if (!child)
                    continue;
                if (!inside || ++parents[child] > 1) {
                    if (++wrong <= DUMP_EXAMPLE_LIMIT)
                        printf("%s: node %u (%s) is a child twice or crosses modules\n", program->path, child,
                            xr_hir_node_kind_name(view->nodes[child - 1].kind));
                }
            }
            if (!in_source_order(view, node) && ++wrong <= DUMP_EXAMPLE_LIMIT)
                printf("%s: the children of %s node %u at %s:%u:%u are out of order\n", program->path,
                    xr_hir_node_kind_name(node->kind), i, program->modules[m].name, view->spans[i - 1].line,
                    view->spans[i - 1].column);
            bool names = node->kind == XR_HIR_NODE_REFERENCE || node->kind == XR_HIR_NODE_BIND ||
                node->kind == XR_HIR_NODE_NAME || node->kind == XR_HIR_NODE_THIS;
            if (names && (!node->data || node->data > view->definition_count) && ++wrong <= DUMP_EXAMPLE_LIMIT)
                printf("%s: %s node %u names nothing\n", program->path, xr_hir_node_kind_name(node->kind), i);
        }
    }
    /* Lengths inside written types hang off the type and not off a node. */
    for (uint32_t t = 0; t < view->type_count; ++t)
        ++parents[view->types[t].length];
    for (uint32_t i = 1; i <= view->node_count; ++i)
        if (!parents[i] && ++wrong <= DUMP_EXAMPLE_LIMIT)
            printf("%s: %s node %u at %u:%u has no parent\n", program->path,
                xr_hir_node_kind_name(view->nodes[i - 1].kind), i, view->spans[i - 1].line, view->spans[i - 1].column);
    if (count_mixed(program) && ++wrong)
        printf("%s: the nodes under one node mix with others\n", program->path);
    program->totals->malformed += wrong != 0;
    xr_compile_resources_free(parents);
}
