/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * hirdump_types.inc.c - Compare expression types with the compiler's own answer
 *
 * KEY CONCEPT:
 *   The compiler records the type of every expression it checked, after the
 *   conversion its place asks for. The tree keeps that conversion as a node of
 *   its own, so the outermost conversion of an expression answers for it. What
 *   an operator or a condition does to bring its operands to one type is part
 *   of that expression for the compiler, so those operands answer themselves.
 *   The few other places where the two notes differ have a role below.
 *   An expression without a type is waiting: it is counted and is no answer.
 */
typedef enum DumpRole {
    DUMP_ROLE_PLAIN,
    DUMP_ROLE_OPERAND, /* of an operator, or an end of a range */
    DUMP_ROLE_ELEMENT, /* of an array; the interface all elements share comes after */
    DUMP_ROLE_LENT,    /* a function value that the call does not keep; a task keeps its own */
    DUMP_ROLE_TRIED,   /* under `try!`, which the tree converts as a whole */
    DUMP_ROLE_ERASED   /* the error of a task result, kept as any error */
} DumpRole;

typedef struct DumpSpanNode {
    uint32_t module;
    XrHirSpan span;
    uint32_t origin;
} DumpSpanNode;

/* How far syntax ids of one module moved between the two parses. */
typedef struct DumpShift {
    int64_t distance;
    uint32_t votes;
} DumpShift;

typedef struct DumpTypes {
    DumpProgram *program;
    const XrXirSourceView *source;
    const uint32_t *modules;
    DumpShift *shifts;
    XrHirId *converted; /* the outermost conversion of each node its place asked for */
    uint8_t *roles;     /* DumpRole of that place */
} DumpTypes;

static int compare_spans(const void *a, const void *b) {
    const DumpSpanNode *x = a, *y = b;
    uint32_t left[] = {x->module, x->span.line, x->span.column, x->span.end_line, x->span.end_column};
    uint32_t right[] = {y->module, y->span.line, y->span.column, y->span.end_line, y->span.end_column};
    for (size_t i = 0; i < sizeof(left) / sizeof(*left); ++i)
        if (left[i] != right[i])
            return left[i] < right[i] ? -1 : 1;
    return 0;
}

static XrHirSpan written_span(XrXirSourceRange range) {
    XrHirSpan span = {0};
    if (range.line > 0) {
        span.line = (uint32_t)range.line;
        span.column = range.column > 0 ? (uint32_t)range.column : 0;
        span.end_line = range.end_line > 0 ? (uint32_t)range.end_line : 0;
        span.end_column = range.end_column > 0 ? (uint32_t)range.end_column : 0;
    }
    return span;
}

/* Both parses number one module in the same order, from different starts. The
 * distance most places agree on is the right one. Several nodes with one span
 * cannot tell which of them is meant, so they have no vote. */
static void find_shifts(DumpTypes *types, DumpSpanNode *nodes) {
    const XrHirTreeView *view = types->program->view;
    size_t count = 0;
    for (uint32_t m = 0; m < view->module_count; ++m) {
        uint32_t first = view->modules[m].first_node - 1;
        for (uint32_t i = first; i < first + view->modules[m].node_count; ++i)
            if (view->nodes[i].origin && !(view->nodes[i].flags & XR_HIR_FLAG_SYNTHESIZED))
                nodes[count++] = (DumpSpanNode){m, view->spans[i], view->nodes[i].origin};
    }
    qsort(nodes, count, sizeof(*nodes), compare_spans);
    for (uint32_t e = 0; e < types->source->expression_count; ++e) {
        const XrXirSourceExpression *known = &types->source->expressions[e];
        DumpSpanNode key = {types->modules[known->range.module], written_span(known->range), 0};
        const DumpSpanNode *found = key.module == UINT32_MAX ? NULL :
            bsearch(&key, nodes, count, sizeof(*nodes), compare_spans);
        if (!found || (found > nodes && !compare_spans(found - 1, found)) ||
            (found + 1 < nodes + count && !compare_spans(found + 1, found)))
            continue;
        DumpShift *shift = &types->shifts[key.module];
        int64_t distance = (int64_t)known->node - found->origin;
        if (shift->distance == distance)
            ++shift->votes;
        else if (shift->votes)
            --shift->votes;
        else
            *shift = (DumpShift){distance, 1};
    }
}

static bool same_words(const DumpProgram *program, XrHirTextId text, XrXirLiteral literal) {
    size_t length = 0;
    const char *bytes = xr_hir_tree_text(program->view, text, &length);
    return length == literal.length && !memcmp(bytes, literal.bytes, length);
}

static bool same_nominal(const DumpTypes *types, const XrXirNominalType *known, const XrXirNominalType *found) {
    const XrXirNominalDeclaration *declared = &types->source->types->nominals->declarations[known->declaration];
    const XrHirDefinition *definition =
        &types->program->view->definitions[types->program->view->nominals[found->declaration] - 1];
    if (!same_words(types->program, definition->name, declared->name))
        return false;
    const char *module = definition->module < types->program->module_count ?
        types->program->modules[definition->module].name : XIR_PRELUDE_CANONICAL;
    return strlen(module) == declared->module.length &&
        !memcmp(module, declared->module.bytes, declared->module.length);
}

/* The compiler finds out from the bodies whether a function value needs the
 * main thread. The tree leaves that open, so the answer is not compared. */
static uint32_t callable_promises(const XrXirTypeNode *node) {
    return node->kind == XR_XIR_TYPE_CALLABLE ? node->flags & ~(uint32_t)XR_XIR_CALLABLE_ROOT_MASK : node->flags;
}

static bool same_type(const DumpTypes *types, XrXirType known, XrXirType found, uint32_t depth);

/* Each side orders the members by its own type numbers. */
static bool same_members(const DumpTypes *types, const XrXirTypeNode *a, const XrXirTypeNode *b, uint32_t depth) {
    for (uint32_t i = 0; i < a->parameter_count; ++i) {
        bool found = false;
        for (uint32_t j = 0; j < b->parameter_count && !found; ++j)
            found = same_type(types, a->parameters[i].type, b->parameters[j].type, depth + 1);
        if (!found)
            return false;
    }
    return true;
}

static bool same_type(const DumpTypes *types, XrXirType known, XrXirType found, uint32_t depth) {
    const XrXirTypeNode *a = xr_xir_type_node(types->source->types, known);
    const XrXirTypeNode *b = xr_xir_type_node(types->program->view->pool, found);
    if (!a || !b || depth > 64)
        return !a && !b && known == found;
    if (a->kind != b->kind || a->parameter_count != b->parameter_count || callable_promises(a) != callable_promises(b))
        return false;
    if (a->kind == XR_XIR_TYPE_NOMINAL) {
        if (a->nominal.argument_count != b->nominal.argument_count || !same_nominal(types, &a->nominal, &b->nominal))
            return false;
        for (uint32_t i = 0; i < a->nominal.argument_count; ++i)
            if (!same_type(types, a->nominal.arguments[i], b->nominal.arguments[i], depth + 1))
                return false;
        return true;
    }
    if (a->kind == XR_XIR_TYPE_UNION || a->kind == XR_XIR_TYPE_DATA_UNION)
        return same_members(types, a, b, depth);
    for (uint32_t i = 0; i < xr_xir_type_parameter_slots(a); ++i)
        if (a->parameters[i].mode != b->parameters[i].mode ||
            !same_type(types, a->parameters[i].type, b->parameters[i].type, depth + 1))
            return false;
    return same_type(types, a->element, b->element, depth + 1) && same_type(types, a->result, b->result, depth + 1);
}

static void print_pool_type(const DumpProgram *program, const XrXirTypes *pool, XrXirType type, uint32_t depth) {
    static const char *const scalars[] = {"()", "bool", "i64", "string", "?", "i8", "i16", "i32", "u8", "u16", "u32",
        "u64", "f32", "f64", "Error", "?", "rune", "Never", "BufferStorage", "JSON.Value"};
    static const char *const kinds[] = {"?", "fn", "Array", "Cell", "?", "Optional", "Tuple", "Atomic", "Task", "Map",
        "Set", "Slice", "MutSlice", "Iterator", "Channel", "ErrorUnion", "Ptr", "MutPtr", "Fixed", "Union", "Sender",
        "Receiver"};
    const XrXirTypeNode *node = xr_xir_type_node(pool, type);
    if (!node) {
        if ((uint32_t)type < sizeof(scalars) / sizeof(*scalars))
            printf("%s", scalars[type]);
        else
            printf("T%u", (unsigned)type - XR_XIR_TYPE_PARAMETER_BASE);
        return;
    }
    if (depth > 6) {
        printf("...");
        return;
    }
    if (node->kind == XR_XIR_TYPE_NOMINAL) {
        bool mine = pool == program->view->pool;
        const XrXirLiteral *name = mine ? NULL : &pool->nominals->declarations[node->nominal.declaration].name;
        if (mine)
            printf("%s", xr_hir_tree_text(program->view,
                program->view->definitions[program->view->nominals[node->nominal.declaration] - 1].name, NULL));
        else
            printf("%.*s", (int)name->length, name->bytes);
        for (uint32_t i = 0; i < node->nominal.argument_count; ++i) {
            putchar(i ? ',' : '<');
            print_pool_type(program, pool, node->nominal.arguments[i], depth + 1);
        }
        printf("%s", node->nominal.argument_count ? ">" : "");
        return;
    }
    printf("%s[", kinds[node->kind]);
    for (uint32_t i = 0; i < xr_xir_type_parameter_slots(node); ++i) {
        printf("%s%s", i ? "," : "", node->parameters[i].mode ? "mode " : "");
        print_pool_type(program, pool, node->parameters[i].type, depth + 1);
    }
    if (node->kind == XR_XIR_TYPE_FIXED_ARRAY)
        printf("%u", node->parameter_count);
    if (node->element || node->kind != XR_XIR_TYPE_TUPLE) {
        putchar(';');
        print_pool_type(program, pool, node->element, depth + 1);
    }
    if (node->result) {
        printf("->");
        print_pool_type(program, pool, node->result, depth + 1);
    }
    printf("%s%u]", node->flags ? "/" : "", node->flags);
}

/* A spread has as many answers as it has elements, and the compiler notes them
 * one by one under the same expression. An element that a parameter takes as a
 * value that may be missing is noted as that. */
static bool is_element(const DumpTypes *types, XrXirType known, XrXirType found) {
    const XrXirTypeNode *tuple = xr_xir_type_node(types->program->view->pool, found);
    const XrXirTypeNode *optional = xr_xir_type_node(types->source->types, known);
    if (optional && optional->kind == XR_XIR_TYPE_NULLABLE && is_element(types, optional->element, found))
        return true;
    for (uint32_t i = 0; tuple && tuple->kind == XR_XIR_TYPE_TUPLE && i < tuple->parameter_count; ++i)
        if (same_type(types, known, tuple->parameters[i].type, 0))
            return true;
    return false;
}

/* The compiler answers with the type before these steps: an object of an array
 * that becomes the interface all elements share, and a function value that
 * keeps more promises than a call that only runs it asks for. */
static bool notes_own_type(const DumpTypes *types, uint32_t role, const XrHirNode *node, const XrHirNode *placed) {
    const XrHirTreeView *view = types->program->view;
    const XrXirTypeNode *own = xr_xir_type_node(view->pool, xr_hir_type_of(node->type));
    const XrXirTypeNode *place = xr_xir_type_node(view->pool, xr_hir_type_of(placed->type));
    if (!own || !place || node == placed)
        return false;
    if (role == DUMP_ROLE_ELEMENT)
        return place->kind == XR_XIR_TYPE_NOMINAL &&
            view->definitions[view->nominals[place->nominal.declaration] - 1].kind == XR_HIR_DEF_INTERFACE;
    return role == DUMP_ROLE_LENT && own->kind == XR_XIR_TYPE_CALLABLE && place->kind == XR_XIR_TYPE_CALLABLE;
}

/* Whether a call passes its argument to a parameter that is not `escaping`. */
static bool lends_argument(const XrHirTreeView *view, const XrHirNode *call, uint32_t argument) {
    const XrHirCall *row = &view->calls[call->data - 1];
    uint32_t parameter = view->arguments[row->first_argument + argument].parameter;
    XrHirId function = row->callable ? view->definitions[row->callable - 1].node : 0;
    if (!function || !parameter || view->nodes[function - 1].kind != XR_HIR_NODE_FUNCTION)
        return false;
    XrHirId place = view->links[view->nodes[function - 1].first + 1 + parameter];
    XrHirSyntaxId type = view->definitions[view->nodes[place - 1].data - 1].type;
    return type && !(view->types[type - 1].flags & XR_HIR_SYNTAX_ESCAPING);
}

static bool names_task_error(const DumpTypes *types, XrHirId path) {
    const XrHirTreeView *view = types->program->view;
    const XrHirNode *row = path ? &view->nodes[path - 1] : NULL;
    if (!row || row->kind != XR_HIR_NODE_REFERENCE || !row->data)
        return false;
    const XrHirDefinition *variant = &view->definitions[row->data - 1];
    return variant->kind == XR_HIR_DEF_VARIANT && variant->parent &&
        !strcmp(xr_hir_tree_text(view, view->definitions[variant->parent - 1].name, NULL), "TaskResult") &&
        !strcmp(xr_hir_tree_text(view, variant->name, NULL), "Error");
}

static uint8_t role_of(const DumpTypes *types, const XrHirNode *node, uint32_t child) {
    const XrHirTreeView *view = types->program->view;
    switch ((XrHirNodeKind)node->kind) {
    case XR_HIR_NODE_BINARY: return node->flags & XR_HIR_FLAG_SYNTHESIZED ? DUMP_ROLE_PLAIN : DUMP_ROLE_OPERAND;
    case XR_HIR_NODE_RANGE: return DUMP_ROLE_OPERAND;
    case XR_HIR_NODE_ARRAY: return DUMP_ROLE_ELEMENT;
    case XR_HIR_NODE_TRY: return node->flags & XR_HIR_FLAG_ASSERT ? DUMP_ROLE_TRIED : DUMP_ROLE_PLAIN;
    case XR_HIR_NODE_CALL: return child && lends_argument(view, node, child - 1) ? DUMP_ROLE_LENT : DUMP_ROLE_PLAIN;
    case XR_HIR_NODE_VARIANT: case XR_HIR_NODE_VARIANT_SHAPE:
        return child && names_task_error(types, view->links[node->first]) ? DUMP_ROLE_ERASED : DUMP_ROLE_PLAIN;
    default: return DUMP_ROLE_PLAIN;
    }
}

static XrHirId unconverted(const XrHirTreeView *view, XrHirId node) {
    while (node && view->nodes[node - 1].kind == XR_HIR_NODE_CONVERT)
        node = view->links[view->nodes[node - 1].first];
    return node;
}

/* Every node learns the outermost conversion around it and its role. */
static void find_places(DumpTypes *types) {
    const XrHirTreeView *view = types->program->view;
    for (uint32_t i = view->node_count; i; --i)
        if (view->nodes[i - 1].kind == XR_HIR_NODE_CONVERT)
            types->converted[view->links[view->nodes[i - 1].first]] = types->converted[i] ? types->converted[i] : i;
    for (uint32_t i = 0; i < view->node_count; ++i) {
        const XrHirNode *node = &view->nodes[i];
        for (uint32_t c = 0; c < node->count; ++c) {
            uint8_t role = role_of(types, node, c);
            XrHirId child = role ? unconverted(view, view->links[node->first + c]) : 0;
            types->roles[child] = child ? role : DUMP_ROLE_PLAIN;
            if (role == DUMP_ROLE_TRIED && !types->converted[child])
                types->converted[child] = types->converted[i + 1];
        }
    }
    for (uint32_t i = 0; i < view->node_count; ++i) {
        const XrHirNode *go = &view->nodes[i];
        const XrHirNode *call = go->kind == XR_HIR_NODE_GO ? &view->nodes[view->links[go->first] - 1] : NULL;
        for (uint32_t c = 0; call && call->kind == XR_HIR_NODE_CALL && c < call->count; ++c) {
            XrHirId child = unconverted(view, view->links[call->first + c]);
            if (types->roles[child] == DUMP_ROLE_LENT)
                types->roles[child] = DUMP_ROLE_PLAIN;
        }
    }
}

/* The compiler keeps the error of a task result as any error, and the enum or
 * the set of enums it is beside it. */
static bool is_erased(const DumpTypes *types, XrHirId id, XrXirType known, XrHirTypeId found) {
    const XrHirTreeView *view = types->program->view;
    const XrHirNode *node = &view->nodes[id - 1];
    if (node->kind == XR_HIR_NODE_REFERENCE && node->data)
        id = view->definitions[node->data - 1].node;
    const XrXirTypeNode *own = xr_xir_type_node(view->pool, xr_hir_type_of(found));
    return id && types->roles[id] == DUMP_ROLE_ERASED && known == XR_XIR_ERROR && own &&
        (own->kind == XR_XIR_TYPE_NOMINAL || own->kind == XR_XIR_TYPE_UNION);
}

/* An expression over one without a type is not the first to wait. */
static bool waits_for_another(const XrHirTreeView *view, XrHirId id) {
    const XrHirNode *node = &view->nodes[id - 1];
    if (node->kind == XR_HIR_NODE_REFERENCE && node->data) {
        XrHirDefId definition = node->data;
        uint32_t kind = view->definitions[definition - 1].kind;
        return kind == XR_HIR_DEF_BINDING || kind == XR_HIR_DEF_PARAMETER;
    }
    for (uint32_t c = 0; c < node->count; ++c) {
        XrHirId child = view->links[node->first + c];
        if (child && xr_hir_node_kind_class(view->nodes[child - 1].kind) == XR_HIR_CLASS_EXPRESSION &&
            !view->nodes[child - 1].type && (view->nodes[child - 1].kind != XR_HIR_NODE_FIELD || c))
            return true;
    }
    return false;
}

static void compare_type(const DumpTypes *types, const XrXirSourceExpression *known) {
    DumpProgram *program = types->program;
    const XrHirTreeView *view = program->view;
    DumpTotals *totals = program->totals;
    uint32_t module = types->modules[known->range.module];
    if (module == UINT32_MAX || !known->type.known)
        return;
    int64_t syntax = (int64_t)known->node - types->shifts[module].distance;
    XrHirId id = syntax > 0 && syntax <= UINT32_MAX ? xr_hir_tree_node_of(view, (uint32_t)syntax) : 0;
    const XrHirNode *node = id ? &view->nodes[id - 1] : NULL;
    if (!node || xr_hir_node_kind_class(node->kind) != XR_HIR_CLASS_EXPRESSION) {
        ++totals->types_elsewhere;
        return;
    }
    ++totals->types;
    uint32_t kind = node->kind;
    const XrHirNode *placed = types->converted[id] ? &view->nodes[types->converted[id] - 1] : node;
    const XrXirTypeNode *optional = xr_xir_type_node(view->pool, xr_hir_type_of(placed->type));
    /* The compiler makes a literal the optional of itself before it meets the
     * other operand, and widens any operand afterwards. */
    uint32_t role = types->roles[id];
    bool wrapped = role == DUMP_ROLE_OPERAND && optional && optional->kind == XR_XIR_TYPE_NULLABLE &&
        same_type(types, known->type.type, xr_hir_type_of(placed->type), 0);
    bool early = role == DUMP_ROLE_TRIED && same_type(types, known->type.type, xr_hir_type_of(node->type), 0);
    if ((role != DUMP_ROLE_OPERAND || wrapped) && !early && !notes_own_type(types, role, node, placed))
        node = placed;
    if (!node->type) {
        ++totals->type_waiting[kind];
        if (program->options->waiting && !waits_for_another(view, id)) {
            printf("%s: %s at %s:%d:%d has no type yet, the compiler says ", program->path,
                xr_hir_node_kind_name(kind), program->modules[module].name, known->range.line, known->range.column);
            print_pool_type(program, types->source->types, known->type.type, 0);
            putchar('\n');
        }
        return;
    }
    XrXirType found = xr_hir_type_of(node->type);
    if (same_type(types, known->type.type, found, 0) ||
        (kind == XR_HIR_NODE_SPREAD && is_element(types, known->type.type, found)) ||
        is_erased(types, id, known->type.type, node->type)) {
        ++totals->type_agreed[kind];
        return;
    }
    if (++totals->type_different[kind] > DUMP_EXAMPLE_LIMIT)
        return;
    printf("%s: type of %s at %s:%d:%d is ", program->path, xr_hir_node_kind_name(kind),
        program->modules[module].name, known->range.line, known->range.column);
    print_pool_type(program, types->source->types, known->type.type, 0);
    printf(", the tree says ");
    print_pool_type(program, view->pool, found, 0);
    putchar('\n');
}

static void compare_types(DumpProgram *program, const XrXirSourceView *source, const uint32_t *modules) {
    DumpTypes types = {.program = program, .source = source, .modules = modules};
    const XrHirTreeView *view = program->view;
    DumpSpanNode *nodes = NULL;
    if (xr_compile_resources_calloc(program->resources, view->module_count, sizeof(*types.shifts),
            (void **)&types.shifts) == XR_COMPILE_RESOURCE_OK &&
        xr_compile_resources_calloc(program->resources, (size_t)view->node_count + 1, sizeof(*types.converted),
            (void **)&types.converted) == XR_COMPILE_RESOURCE_OK &&
        xr_compile_resources_calloc(program->resources, (size_t)view->node_count + 1, sizeof(*types.roles),
            (void **)&types.roles) == XR_COMPILE_RESOURCE_OK &&
        xr_compile_resources_calloc(program->resources, view->node_count, sizeof(*nodes), (void **)&nodes) ==
            XR_COMPILE_RESOURCE_OK) {
        find_places(&types);
        find_shifts(&types, nodes);
        for (uint32_t e = 0; e < source->expression_count; ++e)
            compare_type(&types, &source->expressions[e]);
    } else {
        ++program->totals->malformed;
    }
    xr_compile_resources_free(nodes);
    xr_compile_resources_free(types.roles);
    xr_compile_resources_free(types.converted);
    xr_compile_resources_free(types.shifts);
}

static void print_types(const DumpTotals *t) {
    uint64_t agreed = 0, waiting = 0, different = 0;
    for (uint32_t kind = 0; kind < XR_HIR_NODE_KIND_COUNT; ++kind) {
        uint64_t row = t->type_agreed[kind] + t->type_waiting[kind] + t->type_different[kind];
        agreed += t->type_agreed[kind];
        waiting += t->type_waiting[kind];
        different += t->type_different[kind];
        if (row)
            printf("type %s same %" PRIu64 ", waiting %" PRIu64 ", different %" PRIu64 "\n",
                xr_hir_node_kind_name(kind), t->type_agreed[kind], t->type_waiting[kind], t->type_different[kind]);
    }
    printf("types compared %" PRIu64 ", same types %" PRIu64 ", types waiting %" PRIu64, t->types, agreed, waiting);
    printf(", types different %" PRIu64 ", without an expression %" PRIu64 "\n", different, t->types_elsewhere);
}

static bool types_differ(const DumpTotals *t) {
    for (uint32_t kind = 0; kind < XR_HIR_NODE_KIND_COUNT; ++kind)
        if (t->type_different[kind])
            return true;
    return false;
}
