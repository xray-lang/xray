/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * hirdump_print.inc.c - The tree as indented text
 */
static void print_text(const XrHirTreeView *view, XrHirTextId text) {
    size_t length = 0;
    const char *bytes = xr_hir_tree_text(view, text, &length);
    putchar('"');
    for (size_t i = 0; i < length; ++i) {
        unsigned char byte = (unsigned char)bytes[i];
        if (byte < 0x20 || byte == '"' || byte == '\\')
            printf("\\x%02x", byte);
        else
            putchar(byte);
    }
    putchar('"');
}

static void print_definition(const XrHirTreeView *view, XrHirDefId definition) {
    if (!definition) {
        printf(" (none)");
        return;
    }
    const XrHirDefinition *row = &view->definitions[definition - 1];
    printf(" %s#%u ", xr_hir_def_kind_name(row->kind), definition);
    print_text(view, row->name);
    if (row->flags)
        printf(" flags=%x", row->flags);
}

static void print_type(const XrHirTreeView *view, XrHirSyntaxId type) {
    if (!type) {
        printf("-");
        return;
    }
    static const char *const kinds[] = {"poison", "scalar", "string", "bool", "rune", "unit", "null", "named",
        "optional", "union", "function", "tuple", "fixed-array", "list"};
    const XrHirTypeSyntax *row = &view->types[type - 1];
    printf("%s", kinds[row->kind]);
    if (row->kind == XR_HIR_SYNTAX_SCALAR)
        printf(":%u", row->detail);
    if (row->name) {
        putchar(' ');
        print_text(view, row->name);
        printf("#%u", row->target);
    }
    if (!row->count)
        return;
    putchar('(');
    for (uint32_t i = 0; i < row->count; ++i) {
        if (i)
            printf(", ");
        print_type(view, view->links[row->first + i]);
    }
    putchar(')');
}

static void print_payload(const XrHirTreeView *view, const XrHirNode *node) {
    static const char *const forms[] = {"indirect", "direct", "method", "construct", "super", "builtin"};
    switch (node->kind) {
    case XR_HIR_NODE_INT: case XR_HIR_NODE_RUNE: case XR_HIR_NODE_FLOAT: case XR_HIR_NODE_DURATION:
        printf(" 0x%" PRIx64, view->literals[node->data - 1].bits);
        break;
    case XR_HIR_NODE_STRING: case XR_HIR_NODE_REGEX: case XR_HIR_NODE_BYTES:
        putchar(' ');
        print_text(view, view->literals[node->data - 1].text);
        break;
    case XR_HIR_NODE_BINARY: case XR_HIR_NODE_LOGICAL: case XR_HIR_NODE_UNARY:
        printf(" %s", xr_hir_operator_name(node->data));
        break;
    case XR_HIR_NODE_REFERENCE: case XR_HIR_NODE_THIS: case XR_HIR_NODE_BIND: case XR_HIR_NODE_NAME:
    case XR_HIR_NODE_CLOSURE: case XR_HIR_NODE_FUNCTION: case XR_HIR_NODE_PARAMETER: case XR_HIR_NODE_TYPE:
    case XR_HIR_NODE_MEMBER: case XR_HIR_NODE_MODULE:
        print_definition(view, node->data);
        break;
    case XR_HIR_NODE_CAST: case XR_HIR_NODE_TYPE_TEST: case XR_HIR_NODE_TYPE_NAME: case XR_HIR_NODE_SPECIALIZE:
    case XR_HIR_NODE_CATCH: case XR_HIR_NODE_TYPE_SHAPE:
        putchar(' ');
        print_type(view, node->data);
        break;
    case XR_HIR_NODE_CALL:
        printf(" %s", forms[view->calls[node->data - 1].form]);
        if (view->calls[node->data - 1].target)
            print_definition(view, view->calls[node->data - 1].target);
        if (view->calls[node->data - 1].callable)
            printf(view->calls[node->data - 1].fits ? " fills" : " does not fit");
        for (uint32_t a = 0; view->calls[node->data - 1].fits && a + 1 < node->count; ++a)
            printf(" %u", view->arguments[view->calls[node->data - 1].first_argument + a].parameter);
        break;
    case XR_HIR_NODE_HELD: case XR_HIR_NODE_BREAK: case XR_HIR_NODE_CONTINUE:
        printf(" of %%%u", node->data);
        break;
    case XR_HIR_NODE_POISON:
        printf(" %s", xr_hir_poison_name(xr_hir_poison_reason(node->data)));
        break;
    case XR_HIR_NODE_IMPORT: case XR_HIR_NODE_EXPORT:
        putchar(' ');
        print_text(view, view->imports[node->data - 1].specifier);
        break;
    case XR_HIR_NODE_ARRAY: case XR_HIR_NODE_MAP: break;
    default:
        if (node->data)
            printf(" %u", node->data);
    }
    if (node->kind == XR_HIR_NODE_FIELD || node->kind == XR_HIR_NODE_SUPER) {
        putchar(' ');
        print_text(view, node->member ? view->members[node->member - 1].name : 0);
    }
}

static void print_pool_type(const DumpProgram *program, const XrXirTypes *pool, XrXirType type, uint32_t depth);

static void print_node(const DumpProgram *program, XrHirId id, uint32_t depth) {
    const XrHirTreeView *view = program->view;
    printf("%*s", (int)(depth * 2), "");
    if (!id) {
        puts("-");
        return;
    }
    const XrHirNode *node = &view->nodes[id - 1];
    printf("%%%u %s", id, xr_hir_node_kind_name(node->kind));
    print_payload(view, node);
    if (node->flags)
        printf(" flags=%x", node->flags);
    printf(" @%u:%u", view->spans[id - 1].line, view->spans[id - 1].column);
    if (node->type) {
        printf(" : ");
        print_pool_type(program, view->pool, xr_hir_type_of(node->type), 0);
    }
    putchar('\n');
    for (uint32_t i = 0; i < node->count; ++i)
        print_node(program, view->links[node->first + i], depth + 1);
}

/* The entry module comes first in the graph; its dependencies follow. */
static void print_tree(const DumpProgram *program) {
    uint32_t entry = program->alone || program->graph->entry_index < 0 ? 0 : (uint32_t)program->graph->entry_index;
    print_node(program, program->view->modules[entry].root, 0);
}

static void print_unresolved(const DumpProgram *program) {
    const XrHirTreeView *view = program->view;
    for (uint32_t i = 0; i < view->unresolved_count; ++i) {
        const XrHirUnresolved *row = &view->unresolved[i];
        printf("%s: unresolved %s ", program->path, xr_hir_poison_name(row->reason));
        print_text(view, row->name);
        printf(" at %s:%u:%u%s\n", program->modules[row->module].name, row->line, row->column,
            row->syntax ? " in a type" : "");
    }
}
