/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_withdraw.c - Take a reported mistake out of the program
 *
 * KEY CONCEPT:
 *   A program with a mistake is checked again without the statement that holds
 *   it, so the next mistake can be found. Whatever needs a name that went with
 *   the statement goes too and is not reported: it has the same cause.
 */
#include "xhir_tree_internal.h"
#include "../base/xchecks.h"

typedef struct Withdrawal {
    XrHirTree *tree;
    XrHirId *parents;     /* by node */
    bool *definitions;    /* by row, what is gone */
    bool *types;
    XrHirId *unproved;    /* by definition: the statement that no longer tells what it holds */
    bool changed;
} Withdrawal;

static uint32_t rows(const Withdrawal *w, XrHirTableKind table) {
    return w->tree->tables[table].count;
}

static XrHirNode *node_at(const Withdrawal *w, XrHirId node) {
    XR_DCHECK(node && node <= rows(w, XR_HIR_TABLE_NODES), "a withdrawn node belongs to the tree");
    return (XrHirNode *)w->tree->tables[XR_HIR_TABLE_NODES].rows + (node - 1);
}

static bool node_gone(const Withdrawal *w, XrHirId node) {
    return node_at(w, node)->flags & XR_HIR_FLAG_GONE;
}

static XrHirDefinition *definition_at(const Withdrawal *w, XrHirDefId definition) {
    return (XrHirDefinition *)w->tree->tables[XR_HIR_TABLE_DEFINITIONS].rows + (definition - 1);
}

static uint32_t *links_at(const Withdrawal *w, uint32_t first) {
    return (uint32_t *)w->tree->tables[XR_HIR_TABLE_LINKS].rows + first;
}

/* ---- What stands alone ---- */

/* The last statement of a block in an expression gives the value of the block. */
static bool gives_value(const Withdrawal *w, XrHirId statement) {
    for (XrHirId node = statement;;) {
        XrHirId around = w->parents[node - 1];
        const XrHirNode *block = around ? node_at(w, around) : NULL;
        if (!block || block->kind != XR_HIR_NODE_BLOCK || *links_at(w, block->first + block->count - 1) != node)
            return false;
        uint32_t kind = XR_HIR_NODE_BLOCK;
        bool value = false;
        while ((around = w->parents[around - 1])) {
            kind = node_at(w, around)->kind;
            if (kind != XR_HIR_NODE_UNSAFE && kind != XR_HIR_NODE_COMPTIME && kind != XR_HIR_NODE_MATCH &&
                kind != XR_HIR_NODE_ARM)
                break;
            value = true;
        }
        if (!value || !around || kind != XR_HIR_NODE_EVALUATE)
            return value;
        node = around;
    }
}

/* A statement of a block or an arm, what a module declares, or a method of a type. */
static bool stands_alone(const Withdrawal *w, XrHirId node) {
    XrHirId parent = w->parents[node - 1];
    if (!parent)
        return false;
    uint32_t around = node_at(w, parent)->kind, kind = node_at(w, node)->kind;
    if (around == XR_HIR_NODE_BLOCK)
        return !gives_value(w, node);
    if (around == XR_HIR_NODE_ARM)
        return kind == XR_HIR_NODE_ASSIGN || kind == XR_HIR_NODE_UPDATE || kind == XR_HIR_NODE_DESTRUCTURE;
    return around == XR_HIR_NODE_MODULE ||
        (around == XR_HIR_NODE_TYPE && node_at(w, node)->kind == XR_HIR_NODE_FUNCTION);
}

static XrHirId standing_around(const Withdrawal *w, XrHirId node) {
    while (node && !stands_alone(w, node))
        node = w->parents[node - 1];
    return node;
}

static bool ends_flow(uint32_t kind) {
    return kind == XR_HIR_NODE_RETURN || kind == XR_HIR_NODE_THROW || kind == XR_HIR_NODE_BREAK ||
        kind == XR_HIR_NODE_CONTINUE;
}

/* ---- Taking out ---- */

/* A test or an assignment that is gone leaves open what a name holds after it. */
static void forget(Withdrawal *w, XrHirId statement, XrHirId place, bool tested) {
    const XrHirNode *row = node_at(w, place);
    if (row->kind == XR_HIR_NODE_REFERENCE && row->data &&
        (tested || xr_hir_pool_is(w->tree, definition_at(w, row->data)->value, XR_XIR_TYPE_NULLABLE)))
        w->unproved[row->data - 1] = statement;
}

static void forget_tested(Withdrawal *w, XrHirId statement, XrHirId condition) {
    const XrHirNode *row = node_at(w, condition);
    forget(w, statement, condition, false);
    for (uint32_t i = 0; i < row->count; ++i) {
        XrHirId child = *links_at(w, row->first + i);
        if (child && row->kind == XR_HIR_NODE_TYPE_TEST)
            forget(w, statement, child, true);
        if (child)
            forget_tested(w, statement, child);
    }
}

static void mark_under(Withdrawal *w, XrHirId node) {
    XrHirNode *row = node_at(w, node);
    if (row->flags & XR_HIR_FLAG_GONE)
        return;
    row->flags |= XR_HIR_FLAG_GONE;
    XrHirId first = row->count ? *links_at(w, row->first) : 0;
    if (first && row->kind == XR_HIR_NODE_ASSIGN)
        forget(w, node, first, false);
    if (first && (row->kind == XR_HIR_NODE_IF || row->kind == XR_HIR_NODE_LOOP))
        forget_tested(w, node, first);
    for (uint32_t i = 0; i < row->count; ++i) {
        XrHirId child = *links_at(w, row->first + i);
        if (child)
            mark_under(w, child);
    }
}

static void drop_name(Withdrawal *w, XrHirDefId name) {
    XrHirDefinition *row = definition_at(w, name);
    XR_DCHECK(row->kind == XR_HIR_DEF_IMPORT, "only an imported name goes without its node");
    if (!(row->flags & XR_HIR_DEF_GONE))
        w->changed = true;
    row->flags |= XR_HIR_DEF_GONE;
    w->definitions[name - 1] = true;
}

/* What only wraps an item goes with the item: a reader may hold either. */
static void empty(Withdrawal *w, XrHirId node, bool ends) {
    XrHirNode *row = node_at(w, node);
    XrHirId declared = row->kind == XR_HIR_NODE_DECLARE && row->count ? *links_at(w, row->first) : 0;
    if (declared)
        empty(w, declared, ends);
    if (row->kind == XR_HIR_NODE_IMPORT) {
        const XrHirImport *import = (const XrHirImport *)w->tree->tables[XR_HIR_TABLE_IMPORTS].rows + (row->data - 1);
        const uint32_t count = import->member_count ? import->member_count : 1;
        for (uint32_t i = 0; import->first_definition && i < count; ++i)
            drop_name(w, import->first_definition + i);
    }
    mark_under(w, node);
    row->kind = XR_HIR_NODE_POISON;
    row->data = XR_HIR_NODE_POISON << 8 | XR_HIR_POISON_REPORTED;
    row->flags = (row->flags & XR_HIR_FLAG_SYNTHESIZED) | XR_HIR_FLAG_GONE | (ends ? XR_HIR_FLAG_ENDS : 0u);
    row->type = 0;
    row->count = row->member = 0;
    for (XrHirId around = w->parents[node - 1]; around; around = w->parents[around - 1])
        node_at(w, around)->flags |= XR_HIR_FLAG_PARTIAL;
    w->changed = true;
}

/* A type keeps its members in two runs, and its signature the length of the first. */
static void drop_member(Withdrawal *w, XrHirId type, XrHirId member) {
    XrHirNode *row = node_at(w, type);
    uint32_t *members = links_at(w, row->first), at = 0;
    while (at < row->count && members[at] != member)
        ++at;
    XR_DCHECK(at < row->count, "a member stands under its type");
    uint32_t signature = definition_at(w, row->data)->signature;
    XrHirSignature *shape = signature ?
        (XrHirSignature *)w->tree->tables[XR_HIR_TABLE_SIGNATURES].rows + (signature - 1) : NULL;
    if (shape && at < shape->leading)
        --shape->leading;
    for (--row->count; at < row->count; ++at)
        members[at] = members[at + 1];
}

/* Other types answer for the methods of these, and a constructor says what the
 * fields hold, so without it nothing about the type can be told. */
static bool member_carries_type(const Withdrawal *w, XrHirId type, XrHirId member) {
    const XrHirDefinition *owner = definition_at(w, node_at(w, type)->data);
    const XrHirSignature *shape = owner->signature ?
        (const XrHirSignature *)w->tree->tables[XR_HIR_TABLE_SIGNATURES].rows + (owner->signature - 1) : NULL;
    return definition_at(w, node_at(w, member)->data)->kind == XR_HIR_DEF_CONSTRUCTOR ||
        owner->kind == XR_HIR_DEF_INTERFACE || xr_hir_class_overridable(owner) ||
        (shape && (shape->base || shape->interfaces));
}

static void withdraw(Withdrawal *w, XrHirId node) {
    if (!node || node_gone(w, node))
        return;
    XrHirId parent = w->parents[node - 1];
    bool member = node_at(w, parent)->kind == XR_HIR_NODE_TYPE;
    if (member && member_carries_type(w, parent, node)) {
        withdraw(w, standing_around(w, parent));
        return;
    }
    empty(w, node, ends_flow(node_at(w, node)->kind));
    if (member)
        drop_member(w, parent, node);
}

static void withdraw_body(Withdrawal *w, XrHirId function) {
    const XrHirNode *row = node_at(w, function);
    XR_DCHECK(row->kind == XR_HIR_NODE_FUNCTION, "a body belongs to a function");
    XrHirId body = row->count ? *links_at(w, row->first) : 0;
    if (body && node_at(w, body)->kind != XR_HIR_NODE_POISON)
        empty(w, body, true);
}

/* ---- What needs a thing that is gone ---- */

static bool definition_gone(const Withdrawal *w, XrHirDefId definition) {
    return definition && w->definitions[definition - 1];
}

static bool type_gone(const Withdrawal *w, XrHirSyntaxId type) {
    return type && w->types[type - 1];
}

static bool member_gone(const Withdrawal *w, uint32_t first, uint32_t count) {
    const XrHirMemberName *names = w->tree->tables[XR_HIR_TABLE_MEMBERS].rows;
    for (uint32_t i = 0; first && i < count; ++i)
        if (definition_gone(w, names[first - 1 + i].target))
            return true;
    return false;
}

static bool call_needs(const Withdrawal *w, uint32_t row) {
    if (!row)
        return false;
    const XrHirCall *call = (const XrHirCall *)w->tree->tables[XR_HIR_TABLE_CALLS].rows + (row - 1);
    return definition_gone(w, call->target) || definition_gone(w, call->callable) || type_gone(w, call->arguments);
}

static bool needs_what_is_gone(const Withdrawal *w, XrHirId node) {
    const XrHirNode *row = node_at(w, node);
    switch (row->kind) {
    case XR_HIR_NODE_REFERENCE:
        return definition_gone(w, row->data) ||
            (row->data && w->unproved[row->data - 1] && node > w->unproved[row->data - 1]);
    case XR_HIR_NODE_THIS: return definition_gone(w, row->data);
    case XR_HIR_NODE_FIELD: case XR_HIR_NODE_SUPER: return member_gone(w, row->member, 1);
    case XR_HIR_NODE_CALL: return call_needs(w, row->data);
    case XR_HIR_NODE_UNARY: case XR_HIR_NODE_BINARY: return call_needs(w, row->operator_call);
    case XR_HIR_NODE_AGGREGATE: case XR_HIR_NODE_VARIANT: case XR_HIR_NODE_VARIANT_SHAPE:
        return row->count && member_gone(w, row->data, row->count - 1);
    case XR_HIR_NODE_CAST: case XR_HIR_NODE_TYPE_TEST: case XR_HIR_NODE_TYPE_NAME: case XR_HIR_NODE_TYPE_SHAPE:
    case XR_HIR_NODE_SPECIALIZE: case XR_HIR_NODE_CATCH: case XR_HIR_NODE_DESTRUCTURE: return type_gone(w, row->data);
    default: return false;
    }
}

static bool signature_gone(const Withdrawal *w, uint32_t row) {
    if (!row)
        return false;
    const XrHirSignature *signature =
        (const XrHirSignature *)w->tree->tables[XR_HIR_TABLE_SIGNATURES].rows + (row - 1);
    return type_gone(w, signature->result) || type_gone(w, signature->throws_type) || type_gone(w, signature->base) ||
        type_gone(w, signature->interfaces) || type_gone(w, signature->conditions);
}

static void spread_types(Withdrawal *w) {
    const XrHirTypeSyntax *types = w->tree->tables[XR_HIR_TABLE_TYPES].rows;
    for (bool more = true; more;) {
        more = false;
        for (uint32_t t = 0; t < rows(w, XR_HIR_TABLE_TYPES); ++t) {
            bool gone = definition_gone(w, types[t].target);
            for (uint32_t i = 0; !gone && i < types[t].count; ++i)
                gone = type_gone(w, *links_at(w, types[t].first + i));
            if (gone && !w->types[t])
                w->types[t] = more = w->changed = true;
        }
    }
}

/* A definition goes with its node and with its owner. One that names a type
 * that is gone takes along what it stands in. */
static void spread_definitions(Withdrawal *w) {
    for (XrHirDefId d = 1; d <= rows(w, XR_HIR_TABLE_DEFINITIONS); ++d) {
        const XrHirDefinition *row = definition_at(w, d);
        if (!w->definitions[d - 1] && ((row->node && node_gone(w, row->node)) || definition_gone(w, row->parent) ||
                (row->kind == XR_HIR_DEF_IMPORT && definition_gone(w, row->target))))
            w->definitions[d - 1] = w->changed = true;
        if (w->definitions[d - 1] && (row->kind != XR_HIR_DEF_IMPORT || !row->node))
            continue;
        if (type_gone(w, row->type) || signature_gone(w, row->signature) || w->definitions[d - 1]) {
            XrHirId node = row->node ? row->node : row->parent ? definition_at(w, row->parent)->node : 0;
            withdraw(w, standing_around(w, node));
        }
    }
}

static void spread(Withdrawal *w) {
    do {
        w->changed = false;
        spread_definitions(w);
        spread_types(w);
        for (XrHirId node = 1; node <= rows(w, XR_HIR_TABLE_NODES); ++node)
            if (!node_gone(w, node) && needs_what_is_gone(w, node))
                withdraw(w, standing_around(w, node));
    } while (w->changed);
}

/* ---- Operations ---- */

static void withdrawal_close(Withdrawal *w) {
    xr_compile_resources_free(w->parents);
    xr_compile_resources_free(w->definitions);
    xr_compile_resources_free(w->types);
    xr_compile_resources_free(w->unproved);
}

static bool withdrawal_rows(Withdrawal *w, uint32_t count, size_t size, void *slot) {
    XrCompileResourceStatus status = xr_compile_resources_calloc(w->tree->resources, count ? count : 1, size, slot);
    if (status != XR_COMPILE_RESOURCE_OK && xr_hir_tree_healthy(w->tree))
        w->tree->status = status;
    return status == XR_COMPILE_RESOURCE_OK;
}

static bool withdrawal_open(Withdrawal *w, XrHirTree *tree) {
    *w = (Withdrawal){.tree = tree};
    uint32_t nodes = rows(w, XR_HIR_TABLE_NODES), definitions = rows(w, XR_HIR_TABLE_DEFINITIONS);
    if (!withdrawal_rows(w, nodes, sizeof(*w->parents), &w->parents) ||
        !withdrawal_rows(w, definitions, sizeof(*w->definitions), &w->definitions) ||
        !withdrawal_rows(w, rows(w, XR_HIR_TABLE_TYPES), sizeof(*w->types), &w->types) ||
        !withdrawal_rows(w, definitions, sizeof(*w->unproved), &w->unproved)) {
        withdrawal_close(w);
        return false;
    }
    for (XrHirId node = 1; node <= nodes; ++node) {
        const XrHirNode *row = node_at(w, node);
        for (uint32_t i = 0; i < row->count; ++i) {
            XrHirId child = *links_at(w, row->first + i);
            if (child)
                w->parents[child - 1] = node;
        }
    }
    return true;
}

static void withdraw_mistake(Withdrawal *w, const XrHirMistake *mistake) {
    if (mistake->name) {
        drop_name(w, mistake->name);
        return;
    }
    XrHirId function = mistake->body ? mistake->node : 0;
    while (function && node_at(w, function)->kind != XR_HIR_NODE_FUNCTION)
        function = w->parents[function - 1];
    if (function)
        withdraw_body(w, function);
    else
        withdraw(w, standing_around(w, mistake->node));
}

/* The bodies that lack a statement. A closure is a value, so what uses it goes. */
static void withdraw_partial(Withdrawal *w) {
    for (XrHirId node = 1; node <= rows(w, XR_HIR_TABLE_NODES); ++node) {
        const XrHirNode *row = node_at(w, node);
        if (row->kind != XR_HIR_NODE_FUNCTION || !(row->flags & XR_HIR_FLAG_PARTIAL) || row->flags & XR_HIR_FLAG_GONE)
            continue;
        XrHirId around = w->parents[node - 1];
        if (around && node_at(w, around)->kind == XR_HIR_NODE_CLOSURE)
            withdraw(w, standing_around(w, around));
        else
            withdraw_body(w, node);
    }
}

XR_FUNC XrCompileResourceStatus xr_hir_tree_withdraw(XrHirTree *tree, const XrHirMistake *mistakes, uint32_t count,
    bool whole, bool *taken) {
    XR_DCHECK(tree && (mistakes || !count), "mistakes belong to a tree");
    XR_DCHECK(taken, "the answer has a place");
    Withdrawal w;
    *taken = false;
    if (!withdrawal_open(&w, tree))
        return tree->status;
    for (uint32_t i = 0; i < count; ++i)
        if (mistakes[i].name ? mistakes[i].name <= rows(&w, XR_HIR_TABLE_DEFINITIONS) :
                mistakes[i].node && mistakes[i].node <= rows(&w, XR_HIR_TABLE_NODES))
            withdraw_mistake(&w, &mistakes[i]);
    *taken = w.changed;
    spread(&w);
    if (whole) {
        withdraw_partial(&w);
        spread(&w);
    }
    withdrawal_close(&w);
    return XR_COMPILE_RESOURCE_OK;
}

static bool starts_before(const XrHirSpan *span, uint32_t line, uint32_t column) {
    return span->line && (span->line < line || (span->line == line && span->column <= column));
}

/* Not every statement has an end. Then it reaches as far as what it stands in. */
static bool ends_behind(const XrHirSpan *span, uint32_t line, uint32_t column) {
    return !span->end_line || line < span->end_line || (line == span->end_line && column <= span->end_column);
}

/* Whether `node` is `around` or a part of it. */
static bool stands_in(const Withdrawal *w, XrHirId node, XrHirId around) {
    while (node && node != around)
        node = w->parents[node - 1];
    return node != 0;
}

XR_FUNC XrCompileResourceStatus xr_hir_tree_at(XrHirTree *tree, uint32_t module, uint32_t line, uint32_t column,
    XrHirId *statement) {
    XR_DCHECK(tree && statement, "a position belongs to a tree, and the answer has a place");
    XR_DCHECK(module < tree->tables[XR_HIR_TABLE_MODULES].count, "a position belongs to a module");
    Withdrawal w;
    *statement = 0;
    if (!withdrawal_open(&w, tree))
        return tree->status;
    const XrHirModule *row = (const XrHirModule *)tree->tables[XR_HIR_TABLE_MODULES].rows + module;
    const XrHirSpan *spans = tree->tables[XR_HIR_TABLE_SPANS].rows;
    XrHirId found = 0, written = 0;
    for (XrHirId node = row->first_node; node < row->first_node + row->node_count; ++node) {
        if (!starts_before(&spans[node - 1], line, column))
            continue;
        if (stands_alone(&w, node))
            found = node;
        if (spans[node - 1].end_line && ends_behind(&spans[node - 1], line, column))
            written = node;
    }
    /* A declaration may end with its name while its value goes on behind it. */
    for (XrHirId around = found; around; around = w.parents[around - 1])
        if (!ends_behind(&spans[around - 1], line, column) && !stands_in(&w, written, around))
            found = standing_around(&w, w.parents[around - 1]);
    withdrawal_close(&w);
    if (found && !(node_at(&w, found)->flags & XR_HIR_FLAG_GONE))
        *statement = found;
    return XR_COMPILE_RESOURCE_OK;
}
