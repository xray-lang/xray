/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_build.c - Build the program tree from parsed modules
 *
 * KEY CONCEPT:
 *   Three passes. Every module first declares its items, so order inside a
 *   file does not matter. Imports then find what they name. Bodies come last
 *   and see a complete set of module names. A library module that a body turns
 *   out to need goes through the first two passes at once and waits for its own
 *   bodies. Nothing here needs a type: what only a type can decide, such as
 *   which method a call selects, stays open.
 */
#include "xhir_comparison.h"
#include "xhir_tree_internal.h"
#include "../base/xchecks.h"
#include "../frontend/parser/xast_nodes.h"
#include "../frontend/parser/xtype_ref.h"
#include "../shared/xr_core_intrinsic.h"
#include "../shared/xr_link_mode.h"
#include "../shared/xnative_registry.h"
#include <string.h>

enum { HIR_DEPTH_LIMIT = 2048, HIR_POLL_INTERVAL = 1024 };

typedef struct HirLoop {
    struct HirLoop *parent;
    XrHirTextId label;
    XrHirId node;
} HirLoop;

/* One visible local name. The previous row of the same name comes back when
 * this one leaves scope. */
typedef struct HirShadow {
    XrHirTextId name;
    XrHirDefId definition;
    uint32_t previous;
} HirShadow;

typedef struct HirBuilder {
    XrHirTree *tree;
    const XrHirTreeInput *input; /* of the tree; its modules grow */
    uint32_t module;
    XrHirDefId module_def, function, receiver;
    XrHirDefId base; /* what the class around extends */
    uint32_t *pending; uint32_t pending_count, pending_capacity; /* children of open nodes */
    const AstNode **spine; uint32_t spine_count, spine_capacity;  /* left operands not yet built */
    HirShadow *shadows; uint32_t shadow_count, shadow_capacity;
    uint32_t *visible; uint32_t visible_capacity;                 /* one-based shadow of each text */
    uint32_t alternatives;                                        /* one-based first shadow of this arm */
    XrHirId whole;                                                /* what the names bound now are parts of */
    HirLoop *loop;
    uint32_t depth, polled;
    XrHirNode sink;
    XrHirDefinition absent;
} HirBuilder;

static XrHirId build(HirBuilder *b, const AstNode *node);

static bool healthy(const HirBuilder *b) {
    return xr_hir_tree_healthy(b->tree);
}

static void fail(HirBuilder *b, XrCompileResourceStatus status) {
    if (healthy(b))
        b->tree->status = status;
}

/* ---- Rows ---- */

/* These addresses last until the next append. */
static XrHirNode *node_at(HirBuilder *b, XrHirId node) {
    XrHirTable *table = &b->tree->tables[XR_HIR_TABLE_NODES];
    return node && node <= table->count ? (XrHirNode *)table->rows + node - 1 : &b->sink;
}

static XrHirDefinition *def_at(HirBuilder *b, XrHirDefId definition) {
    XrHirTable *table = &b->tree->tables[XR_HIR_TABLE_DEFINITIONS];
    return definition && definition <= table->count ?
        (XrHirDefinition *)table->rows + definition - 1 : &b->absent;
}

static uint32_t row_count(const HirBuilder *b, XrHirTableKind table) {
    return b->tree->tables[table].count;
}

static XrHirTextId text_of(HirBuilder *b, const char *text) {
    return text ? xr_hir_tree_intern(b->tree, text, strlen(text)) : 0;
}

/* Until the next text. */
static const char *text_bytes(const HirBuilder *b, XrHirTextId text) {
    const XrHirText *rows = b->tree->tables[XR_HIR_TABLE_TEXTS].rows;
    return (const char *)b->tree->tables[XR_HIR_TABLE_BYTES].rows + rows[text - 1].offset;
}

static bool text_is(const char *text, const char *expected) {
    return text && !strcmp(text, expected);
}

static XrHirSpan span_of(const AstNode *node) {
    XrHirSpan span = {0};
    if (node && node->line > 0) {
        span.line = (uint32_t)node->line;
        span.column = node->column > 0 ? (uint32_t)node->column : 0;
        span.end_line = node->end_line > 0 ? (uint32_t)node->end_line : 0;
        span.end_column = node->end_column > 0 ? (uint32_t)node->end_column : 0;
    }
    return span;
}

static XrHirSpan position_span(int line, int column) {
    return line > 0 && column > 0 ? (XrHirSpan){(uint32_t)line, (uint32_t)column, 0, 0} : (XrHirSpan){0};
}

static XrHirSpan name_span(int line, int column, const char *name) {
    XrHirSpan span = {0};
    if (line > 0 && column > 0 && name) {
        span.line = span.end_line = (uint32_t)line;
        span.column = (uint32_t)column;
        span.end_column = span.column + (uint32_t)strlen(name);
    }
    return span;
}

/* ---- Nodes ---- */

static void map_syntax(HirBuilder *b, const AstNode *syntax, XrHirId node) {
    if (!healthy(b) || !syntax || !syntax->node_id || !node)
        return;
    uint32_t known = row_count(b, XR_HIR_TABLE_SYNTAX_NODES);
    if (syntax->node_id > known &&
        !xr_hir_tree_append(b->tree, XR_HIR_TABLE_SYNTAX_NODES, syntax->node_id - known))
        return;
    ((XrHirId *)b->tree->tables[XR_HIR_TABLE_SYNTAX_NODES].rows)[syntax->node_id - 1] = node;
}

/* A node is numbered before its children, so a child can name it. */
static XrHirId open_hidden(HirBuilder *b, XrHirNodeKind kind, const AstNode *origin) {
    XrHirNode *row = xr_hir_tree_append(b->tree, XR_HIR_TABLE_NODES, 1);
    XrHirSpan *span = row ? xr_hir_tree_append(b->tree, XR_HIR_TABLE_SPANS, 1) : NULL;
    if (!span)
        return 0;
    XrHirId node = row_count(b, XR_HIR_TABLE_NODES);
    row = node_at(b, node);
    row->kind = kind;
    row->flags = XR_HIR_FLAG_SYNTHESIZED;
    row->origin = origin ? origin->node_id : 0;
    *span = span_of(origin);
    if (++b->polled % HIR_POLL_INTERVAL == 0 && b->input->control)
        fail(b, xr_compile_request_control_poll(b->input->control));
    return node;
}

static XrHirId open_node(HirBuilder *b, XrHirNodeKind kind, const AstNode *syntax) {
    XrHirId node = open_hidden(b, kind, syntax);
    node_at(b, node)->flags = 0;
    map_syntax(b, syntax, node);
    return node;
}

static uint32_t children_begin(const HirBuilder *b) {
    return b->pending_count;
}

static void add_child(HirBuilder *b, XrHirId child) {
    if (xr_hir_tree_reserve(b->tree, (void **)&b->pending, &b->pending_capacity,
            b->pending_count + 1, sizeof(*b->pending)))
        b->pending[b->pending_count++] = child;
}

static XrHirId children_end(HirBuilder *b, XrHirId node, uint32_t mark) {
    XR_DCHECK(mark <= b->pending_count, "children close in the order they opened");
    uint32_t count = b->pending_count - mark, first = row_count(b, XR_HIR_TABLE_LINKS);
    uint32_t *links = count ? xr_hir_tree_append(b->tree, XR_HIR_TABLE_LINKS, count) : NULL;
    if (links) {
        memcpy(links, b->pending + mark, count * sizeof(*links));
        node_at(b, node)->first = first;
        node_at(b, node)->count = count;
    }
    b->pending_count = mark;
    return node;
}

static XrHirId close_node(HirBuilder *b, XrHirId node, XrHirId first, XrHirId second, XrHirId third,
    uint32_t count) {
    XrHirId children[] = {first, second, third};
    XR_DCHECK(count <= 3, "a fixed node has at most three children here");
    uint32_t mark = children_begin(b);
    for (uint32_t i = 0; i < count; ++i)
        add_child(b, children[i]);
    return children_end(b, node, mark);
}

static void add_children(HirBuilder *b, AstNode *const *nodes, int count) {
    for (int i = 0; i < count && healthy(b); ++i)
        add_child(b, build(b, nodes ? nodes[i] : NULL));
}

static uint32_t member_row(HirBuilder *b, const char *name, XrNameSpan span) {
    XrHirTextId text = text_of(b, name);
    XrHirMemberName *row = xr_hir_tree_append(b->tree, XR_HIR_TABLE_MEMBERS, 1);
    if (!row)
        return 0;
    row->name = text;
    row->line = span.line > 0 ? (uint32_t)span.line : 0;
    row->column = span.column > 0 ? (uint32_t)span.column : 0;
    return row_count(b, XR_HIR_TABLE_MEMBERS);
}

static void set_span(HirBuilder *b, XrHirId node, XrHirSpan span) {
    if (healthy(b) && node && span.line)
        ((XrHirSpan *)b->tree->tables[XR_HIR_TABLE_SPANS].rows)[node - 1] = span;
}

/* The first of `count` new rows for written extents, or zero. */
static XrHirSpan *range_rows(HirBuilder *b, int count, uint32_t *first) {
    XrHirSpan *rows = count > 0 ? xr_hir_tree_append(b->tree, XR_HIR_TABLE_RANGES, (uint32_t)count) : NULL;
    *first = rows ? row_count(b, XR_HIR_TABLE_RANGES) - (uint32_t)count + 1 : 0;
    return rows;
}

/* A run of member rows, one for each written field. Gives the first ordinal. */
static uint32_t member_rows(HirBuilder *b, char *const *names, const XrNameSpan *spans, int count) {
    uint32_t first = row_count(b, XR_HIR_TABLE_MEMBERS) + 1;
    for (int i = 0; i < count && healthy(b); ++i)
        member_row(b, names ? names[i] : NULL, spans ? spans[i] : (XrNameSpan){0, 0});
    return count > 0 ? first : 0;
}

static void unresolved(HirBuilder *b, XrHirId node, XrHirSyntaxId syntax, XrHirPoison reason,
    XrHirTextId name, XrHirSpan at) {
    XrHirUnresolved *row = xr_hir_tree_append(b->tree, XR_HIR_TABLE_UNRESOLVED, 1);
    if (row)
        *row = (XrHirUnresolved){node, syntax, reason, b->module, name, at.line, at.column};
    if (node) {
        node_at(b, node)->data = reason | node_at(b, node)->kind << 8;
        node_at(b, node)->kind = XR_HIR_NODE_POISON;
    }
}

/* A node that would be of `kind` if `name` meant something. */
static XrHirId poison(HirBuilder *b, const AstNode *syntax, XrHirNodeKind kind, XrHirPoison reason, const char *name) {
    XrHirId node = open_node(b, kind, syntax);
    XrHirTextId text = text_of(b, name);
    if (text) {
        uint32_t member = member_row(b, name, (XrNameSpan){0, 0});
        node_at(b, node)->member = member;
    }
    unresolved(b, node, 0, reason, text, span_of(syntax));
    return node;
}

/* ---- Definitions and scopes ---- */

static XrHirDefId define(HirBuilder *b, XrHirDefKind kind, XrHirDefId parent, const char *name,
    const AstNode *origin, XrHirSpan range) {
    XrHirTextId text = text_of(b, name);
    XrHirDefinition *row = xr_hir_tree_append(b->tree, XR_HIR_TABLE_DEFINITIONS, 1);
    if (!row)
        return 0;
    XrHirDefId definition = row_count(b, XR_HIR_TABLE_DEFINITIONS);
    row->kind = (uint8_t)kind;
    row->module = b->module;
    row->parent = parent;
    row->name = text;
    row->origin = origin ? origin->node_id : 0;
    row->range = range;
    if (parent) {
        XrHirDefinition *owner = def_at(b, parent);
        if (owner->last)
            def_at(b, owner->last)->next = definition;
        else
            owner->first = definition;
        owner->last = definition;
    }
    return definition;
}

/* An alias names only a type, so a value of the same scope may share its name.
 * The owner of an alias carries this bit in the name table. */
#define HIR_ALIAS_SPACE 0x80000000u

static void declare_in(HirBuilder *b, XrHirDefId owner, XrHirDefId definition) {
    XrHirDefId space = def_at(b, definition)->kind == XR_HIR_DEF_ALIAS ? HIR_ALIAS_SPACE : 0;
    XrHirDefId kept = xr_hir_tree_name_add(b->tree, owner | space, def_at(b, definition)->name, definition);
    if (kept && kept != definition)
        def_at(b, kept)->flags |= XR_HIR_DEF_AMBIGUOUS;
}

static uint32_t scope_begin(const HirBuilder *b) {
    return b->shadow_count;
}

static void scope_end(HirBuilder *b, uint32_t mark) {
    while (b->shadow_count > mark) {
        const HirShadow *row = &b->shadows[--b->shadow_count];
        b->visible[row->name] = row->previous;
    }
}

static void bind_local(HirBuilder *b, XrHirDefId definition) {
    XrHirTextId name = def_at(b, definition)->name;
    uint32_t known = b->visible_capacity;
    if (!name || !xr_hir_tree_reserve(b->tree, (void **)&b->visible, &b->visible_capacity, name + 1,
            sizeof(*b->visible)) ||
        !xr_hir_tree_reserve(b->tree, (void **)&b->shadows, &b->shadow_capacity, b->shadow_count + 1,
            sizeof(*b->shadows)))
        return;
    if (b->visible_capacity > known)
        memset(b->visible + known, 0, (b->visible_capacity - known) * sizeof(*b->visible));
    b->shadows[b->shadow_count++] = (HirShadow){name, definition, b->visible[name]};
    b->visible[name] = b->shadow_count;
}

static bool names_type(uint32_t kind) {
    return (kind >= XR_HIR_DEF_CLASS && kind <= XR_HIR_DEF_ALIAS) || kind == XR_HIR_DEF_TYPE_PARAMETER ||
        kind == XR_HIR_DEF_BUILTIN_TYPE;
}

static XrHirDefId find_local(HirBuilder *b, XrHirTextId name, bool type) {
    uint32_t row = name && name < b->visible_capacity ? b->visible[name] : 0;
    XrHirDefId alias = 0;
    for (; row; row = b->shadows[row - 1].previous) {
        XrHirDefId definition = b->shadows[row - 1].definition;
        uint32_t kind = def_at(b, definition)->kind;
        if (type ? names_type(kind) : kind != XR_HIR_DEF_ALIAS)
            return definition;
        alias = kind == XR_HIR_DEF_ALIAS && !alias ? definition : alias;
    }
    return alias;
}

/* The name `owner` declares, with an alias preferred where a type is meant. */
static XrHirDefId find_in(HirBuilder *b, XrHirDefId owner, XrHirTextId name, bool type) {
    XrHirDefId alias = xr_hir_tree_name_find(b->tree, owner | HIR_ALIAS_SPACE, name);
    if (type && alias)
        return alias;
    XrHirDefId found = xr_hir_tree_name_find(b->tree, owner, name);
    return found ? found : alias;
}

/* Whether somebody asks what can stand for the name. The first place counts. */
static bool is_wanted(const HirBuilder *b, XrHirTextId name) {
    return name && name == b->tree->wanted && !row_count(b, XR_HIR_TABLE_OFFERS);
}
static void offer_names(HirBuilder *b, bool type);
static void offer_exports(HirBuilder *b, XrHirDefId module, bool type);
static void offer_space(HirBuilder *b, XrHirDefId space);
static void offer_fields(HirBuilder *b, XrHirDefId owner, uint32_t first, int count);
static void spell(HirBuilder *b, XrHirDefId owner, XrHirTextId name, bool type, XrHirSpan at);
static void offer_one(HirBuilder *b, XrHirTextId name, XrHirDefId definition, bool type, XrHirOfferPlace place);

static XrHirDefId find_export(HirBuilder *b, XrHirDefId module, XrHirTextId name, bool type) {
    if (is_wanted(b, name))
        offer_exports(b, module, type);
    XrHirDefId found = find_in(b, module, name, type);
    return def_at(b, found)->flags & XR_HIR_DEF_EXPORTED ? found : 0;
}

static XrHirDefId module_definition(HirBuilder *b, uint32_t module) {
    const XrHirModule *rows = b->tree->tables[XR_HIR_TABLE_MODULES].rows;
    return module < row_count(b, XR_HIR_TABLE_MODULES) ? rows[module].definition : 0;
}

/* A library module names compiler-supplied functions with two underscores and
 * declares them nowhere. The first use defines the name for its module. */
static XrHirDefId native_name(HirBuilder *b, XrHirTextId name) {
    if (!healthy(b) || !name || !b->input->modules[b->module].library)
        return 0;
    const XrHirText *text = (const XrHirText *)b->tree->tables[XR_HIR_TABLE_TEXTS].rows + name - 1;
    const char *bytes = (const char *)b->tree->tables[XR_HIR_TABLE_BYTES].rows + text->offset;
    if (text->length < 3 || bytes[0] != '_' || bytes[1] != '_')
        return 0;
    XrHirDefId native = define(b, XR_HIR_DEF_NATIVE, b->module_def, NULL, NULL, (XrHirSpan){0});
    if (!native)
        return 0;
    def_at(b, native)->name = name;
    declare_in(b, b->module_def, native);
    return native;
}

/* A name the program does not declare. The language has some, and a library
 * module declares others or gives the meaning of one of these. */
static XrHirDefId find_ambient(HirBuilder *b, XrHirTextId name, bool type) {
    XrHirDefId ambient = xr_hir_tree_name_find(b->tree, 0, name);
    if (def_at(b, ambient)->flags & XR_HIR_DEF_LANGUAGE)
        return ambient;
    XrHirDefId declared = xr_hir_tree_library(b->tree, b->module, 0, name, type);
    if (ambient && !declared)
        def_at(b, ambient)->flags |= XR_HIR_DEF_LANGUAGE;
    return declared ? declared : ambient;
}

/* A member of a namespace the language has. */
static XrHirDefId find_in_space(HirBuilder *b, XrHirDefId space, XrHirTextId name) {
    if (is_wanted(b, name))
        offer_space(b, space);
    (void)xr_hir_tree_library(b->tree, b->module, space, name, true);
    return xr_hir_tree_name_find(b->tree, space, name);
}

/* A class that the program has without an import. */
static bool is_ambient_class(HirBuilder *b, XrHirDefId definition) {
    const XrHirDefinition *row = def_at(b, definition);
    if (row->kind != XR_HIR_DEF_CLASS || row->module == b->module || row->module >= b->input->module_count)
        return false;
    const char *library = b->input->modules[row->module].library;
    return library && !strcmp(library, "prelude");
}

/* Locals, then the module, then what every program can use. */
static XrHirDefId find_name(HirBuilder *b, XrHirTextId name, bool type) {
    if (is_wanted(b, name))
        offer_names(b, type);
    XrHirDefId found = find_local(b, name, type);
    if (!found)
        found = find_in(b, b->module_def, name, type);
    if (def_at(b, found)->flags & XR_HIR_DEF_FORWARD)
        found = 0;
    if (!found)
        found = find_ambient(b, name, type);
    return found ? found : native_name(b, name);
}

/* The field each written name means in the type or variant `owner`. */
static void find_members(HirBuilder *b, XrHirDefId owner, uint32_t first, int count) {
    XrHirMemberName *rows = b->tree->tables[XR_HIR_TABLE_MEMBERS].rows;
    for (int i = 0; i < count && healthy(b); ++i) {
        XrHirMemberName *row = &rows[first - 1 + (uint32_t)i];
        row->target = xr_hir_tree_name_find(b->tree, owner, row->name);
        if (is_wanted(b, row->name))
            offer_fields(b, owner, first, count);
        if (owner && !row->target && xr_hir_tree_spell(b->tree, row->name)) {
            offer_fields(b, owner, first, count);
            xr_hir_tree_spelled(b->tree, b->module, row->line, row->column);
        }
    }
}

static XrHirDefId subject_of(HirBuilder *b, XrHirDefId definition) {
    return xr_hir_tree_subject(b->tree, definition);
}

static bool is_local_value(const XrHirDefinition *definition) {
    return definition->kind == XR_HIR_DEF_PARAMETER || definition->kind == XR_HIR_DEF_RECEIVER ||
        (definition->kind == XR_HIR_DEF_BINDING && !(definition->flags & XR_HIR_DEF_MODULE_LEVEL));
}

/* Using a value of an enclosing function captures it. */
static void note_capture(HirBuilder *b, XrHirId node, XrHirDefId definition) {
    XrHirDefinition *row = def_at(b, definition);
    if (is_local_value(row) && row->parent != b->function) {
        row->flags |= XR_HIR_DEF_CAPTURED;
        node_at(b, node)->flags |= XR_HIR_FLAG_CAPTURED;
    }
}

static void refer(HirBuilder *b, XrHirId node, const char *name, XrHirSpan at) {
    XrHirTextId text = text_of(b, name);
    XrHirDefId definition = find_name(b, text, false);
    if (!definition) {
        uint32_t member = member_row(b, name, (XrNameSpan){(int)at.line, (int)at.column});
        node_at(b, node)->member = member;
        unresolved(b, node, 0, XR_HIR_POISON_UNKNOWN_NAME, text, at);
        spell(b, 0, text, false, at);
        return;
    }
    node_at(b, node)->data = definition;
    note_capture(b, node, definition);
}

#include "xhir_tree_types.inc.c"
#include "xhir_tree_expression.inc.c"
#include "xhir_tree_statement.inc.c"
#include "xhir_tree_items.inc.c"
#include "xhir_tree_offers.inc.c"

static void builder_free(HirBuilder *b) {
    xr_compile_resources_free(b->pending);
    xr_compile_resources_free(b->spine);
    xr_compile_resources_free(b->shadows);
    xr_compile_resources_free(b->visible);
}

/* The definition that the module the owner answers with exports. */
static XrHirDefId ask_library(HirBuilder *b, uint32_t module, const char *space, XrHirTextId name, bool type) {
    XrHirTreeInput *input = &b->tree->input;
    uint32_t found = input->library(input->owner, module, space, text_bytes(b, name), &input->modules,
        &input->module_count);
    receive_modules(b);
    builder_free(b);
    return found ? find_export(b, module_definition(b, found - 1), name, type) : 0;
}

XR_FUNC XrHirDefId xr_hir_tree_library_file(XrHirTree *tree, uint32_t module, const char *file, const char *name) {
    if (!tree->input.library || !xr_hir_tree_healthy(tree))
        return 0;
    HirBuilder builder = {.tree = tree, .input = &tree->input}, *b = &builder;
    const XrHirTextId text = text_of(b, name);
    return text ? ask_library(b, module, file, text, false) : 0;
}

XR_FUNC XrHirDefId xr_hir_tree_write(XrHirTree *tree, uint32_t reader, const char *name, const char *text,
    const uint32_t *targets, uint32_t target_count) {
    XrHirTreeInput *input = &tree->input;
    if (!input->write || !xr_hir_tree_healthy(tree))
        return 0;
    HirBuilder builder = {.tree = tree, .input = input}, *b = &builder;
    const uint32_t found = input->write(input->owner, reader, text, targets, target_count, &input->modules,
        &input->module_count);
    if (found)
        receive_modules(b);
    XrHirDefId written = 0;
    if (found && name) {
        const XrHirDefId module = module_definition(b, found - 1);
        const XrHirTextId item = text_of(b, name);
        written = reader ? find_export(b, module, item, false) : find_in(b, module, item, false);
    }
    builder_free(b);
    return written;
}

XR_FUNC XrHirDefId xr_hir_tree_library(XrHirTree *tree, uint32_t module, XrHirDefId space, XrHirTextId name, bool type) {
    if (!tree->input.library || !xr_hir_tree_healthy(tree) || !name)
        return 0;
    HirBuilder builder = {.tree = tree, .input = &tree->input}, *b = &builder;
    XrHirTextId owner = space ? def_at(b, space)->name : 0;
    XrHirDefId declared = ask_library(b, module, owner ? text_bytes(b, owner) : NULL, name, type);
    XrHirDefId known = declared ? xr_hir_tree_name_find(tree, space, name) : 0;
    if (known)
        def_at(b, known)->target = declared;
    return declared;
}

XR_FUNC void xr_hir_tree_build_bodies(XrHirTree *tree) {
    HirBuilder builder = {.tree = tree, .input = &tree->input};
    while (tree->built_modules < tree->tables[XR_HIR_TABLE_MODULES].count && healthy(&builder))
        build_module(&builder, tree->built_modules++);
    builder_free(&builder);
}

XR_FUNC void xr_hir_tree_publish(XrHirTree *tree) {
    const XrHirTable *tables = tree->tables;
    XrHirTreeView *view = &tree->view;
#define VIEW(field, counter, table) \
    view->field = tables[table].rows; view->counter = tables[table].count
    VIEW(modules, module_count, XR_HIR_TABLE_MODULES);
    VIEW(nodes, node_count, XR_HIR_TABLE_NODES);
    VIEW(links, link_count, XR_HIR_TABLE_LINKS);
    VIEW(definitions, definition_count, XR_HIR_TABLE_DEFINITIONS);
    VIEW(signatures, signature_count, XR_HIR_TABLE_SIGNATURES);
    VIEW(comparison_conditions, comparison_condition_count, XR_HIR_TABLE_COMPARISON_CONDITIONS);
    VIEW(attributes, attribute_count, XR_HIR_TABLE_ATTRIBUTES);
    VIEW(origins, origin_count, XR_HIR_TABLE_ORIGINS);
    VIEW(types, type_count, XR_HIR_TABLE_TYPES);
    VIEW(calls, call_count, XR_HIR_TABLE_CALLS);
    VIEW(arguments, argument_count, XR_HIR_TABLE_ARGUMENTS);
    VIEW(call_types, call_type_count, XR_HIR_TABLE_CALL_TYPES);
    VIEW(members, member_count, XR_HIR_TABLE_MEMBERS);
    VIEW(literals, literal_count, XR_HIR_TABLE_LITERALS);
    VIEW(imports, import_count, XR_HIR_TABLE_IMPORTS);
    VIEW(ranges, range_count, XR_HIR_TABLE_RANGES);
    VIEW(texts, text_count, XR_HIR_TABLE_TEXTS);
    VIEW(bytes, byte_count, XR_HIR_TABLE_BYTES);
    VIEW(syntax_nodes, syntax_node_count, XR_HIR_TABLE_SYNTAX_NODES);
    VIEW(unresolved, unresolved_count, XR_HIR_TABLE_UNRESOLVED);
    VIEW(offers, offer_count, XR_HIR_TABLE_OFFERS);
    VIEW(spellings, spelling_count, XR_HIR_TABLE_SPELLINGS);
#undef VIEW
    view->spans = tables[XR_HIR_TABLE_SPANS].rows;
    memcpy(view->library, tree->library, sizeof(view->library));
    view->nominals = tables[XR_HIR_TABLE_NOMINAL_DEFINITIONS].rows;
    view->pool = &tree->pool;
    XR_CHECK(tables[XR_HIR_TABLE_SPANS].count == view->node_count, "every node has one source range");
}

XR_FUNC XrCompileResourceStatus xr_hir_tree_build(const XrHirTreeInput *input, XrHirTree **output) {
    if (!input || !input->resources || !output || *output || !input->modules || !input->module_count ||
        input->module_count >= UINT32_MAX / 2)
        return XR_COMPILE_RESOURCE_BAD_ARGUMENT;
    for (uint32_t i = 0; i < input->module_count; ++i)
        if (input->modules[i].program && input->modules[i].program->type != AST_PROGRAM)
            return XR_COMPILE_RESOURCE_BAD_ARGUMENT;
    XrHirTree *tree = NULL;
    XrCompileResourceStatus status =
        xr_compile_resources_calloc(input->resources, 1, sizeof(*tree), (void **)&tree);
    if (status != XR_COMPILE_RESOURCE_OK)
        return status;
    tree->resources = input->resources;
    tree->input = *input;
    HirBuilder builder = {.tree = tree, .input = &tree->input};
    tree->wanted = text_of(&builder, input->wanted);
    declare_builtins(&builder);
    receive_modules(&builder);
    builder_free(&builder);
    xr_hir_tree_build_bodies(tree);
    status = tree->status;
    if (status != XR_COMPILE_RESOURCE_OK) {
        xr_hir_tree_free(tree);
        return status;
    }
    xr_hir_tree_publish(tree);
    *output = tree;
    return XR_COMPILE_RESOURCE_OK;
}
