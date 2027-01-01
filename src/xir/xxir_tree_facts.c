/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_tree_facts.c - Facts about a program, read from its tree
 *
 * KEY CONCEPT:
 *   A definition of the tree gets one declaration, and a name in the text one
 *   reference. What is not known stays unknown. Nothing is guessed from text.
 */
#include "xxir_tree_facts.h"
#include "../base/xchecks.h"
#include "xxir_source_query_internal.h"
#include "xxir_type_text.h"
#include "../shared/xnative_declaration.h"
#include "../shared/xr_core_intrinsic.h"
#include "../shared/xr_param_mode.h"
#include "../types/xcompile_memory.h"
#include "../types/xty_interface.h"
#include "../types/xty_nominal.h"
#include "../types/xty_pool.h"
#include <stdio.h>
#include <string.h>

/* Rows that grow while the facts are collected. The snapshot gets one copy. */
typedef struct FactRows {
    void *rows;
    uint32_t count, capacity;
} FactRows;

/* What a declaration stands for: a definition of the tree, or something that
 * the language has without one. */
typedef struct FactOrigin {
    XrHirDefId definition;
    const XrNativeTypeDeclaration *type;     /* a built-in type, or the owner of `member` */
    const XrNativeMemberDeclaration *member;
    const char *aspect;                      /* what every value of the enum `definition` has */
} FactOrigin;

typedef struct SourceFacts {
    const XrHirTreeView *view;
    const XrXirTreeFactsModule *inputs;
    const XrXirCompileContext *context;
    XrXirSourceSnapshot *snapshot;
    XrXirStatus status;
    unsigned char *chunk; /* of the snapshot, for its small arrays */
    size_t chunk_left;
    const char *bytes;    /* the names of the tree, owned by the snapshot */
    FactRows modules, origins, declarations, syntax, references, markers, calls, unresolved, relations, unread, offers;
    uint32_t *ids;        /* of each definition: its declaration, or zero */
    uint32_t *interfaces; /* of each definition: one more than its row among the interfaces, or zero */
    XrHirTypeId *closures; /* of each definition: the type of the function without a name, or zero */
    /* Of each node: the node it stands under, as which child, the function
     * around it, and one more than the reference that its name became. */
    XrHirId *parents;
    uint32_t *slots;
    XrHirDefId *functions;
    uint32_t *named;
    bool *expressed; /* of each written type: it is the name of a type in an expression */
} SourceFacts;

#define FACT_AT(f, table, type, id) ((type *)(f)->table.rows + (id) - 1)

static bool facts_ok(const SourceFacts *f) {
    return f->status == XR_XIR_OK;
}

/* One more zeroed row, or NULL after a failure. */
static void *facts_row(SourceFacts *f, FactRows *table, size_t size) {
    if (!facts_ok(f)) return NULL;
    if (table->count == table->capacity) {
        const uint32_t capacity = table->capacity ? table->capacity * 2 : 64;
        if (capacity <= table->capacity || capacity > SIZE_MAX / size) {
            f->status = XR_XIR_BUDGET;
            return NULL;
        }
        f->status = xir_compile_resource_status(
            xr_compile_resources_resize(f->context->resources, &table->rows, capacity * size));
        if (!facts_ok(f)) return NULL;
        table->capacity = capacity;
    }
    void *row = (unsigned char *)table->rows + table->count++ * size;
    memset(row, 0, size);
    return row;
}

/* The rows for the snapshot. Nothing adds to the table any more. */
static const void *facts_publish(SourceFacts *f, const FactRows *table, size_t size) {
    void *copy = xr_xir_source_snapshot_allocate(f->snapshot, table->count, size, &f->status);
    if (copy) memcpy(copy, table->rows, table->count * size);
    return copy;
}

/* A small zeroed array in the snapshot. */
static void *facts_take(SourceFacts *f, size_t count, size_t size) {
    enum { CHUNK = 1 << 16, LARGE = 1 << 12, ALIGNMENT = sizeof(void *) };
    if (!facts_ok(f) || !count) return NULL;
    if (count > LARGE / size) return xr_xir_source_snapshot_allocate(f->snapshot, count, size, &f->status);
    const size_t bytes = (count * size + ALIGNMENT - 1) / ALIGNMENT * ALIGNMENT;
    if (bytes > f->chunk_left) {
        f->chunk = xr_xir_source_snapshot_allocate(f->snapshot, CHUNK, 1, &f->status);
        f->chunk_left = f->chunk ? CHUNK : 0;
    }
    if (!f->chunk) return NULL;
    void *taken = f->chunk;
    f->chunk += bytes;
    f->chunk_left -= bytes;
    return taken;
}

static const char *facts_copy_text(SourceFacts *f, const char *text) {
    const size_t length = text ? strlen(text) + 1 : 0;
    char *copy = facts_take(f, length, 1);
    if (copy) memcpy(copy, text, length);
    return copy;
}

/* ---- Rows of the tree ---- */

static const XrHirDefinition *facts_def(const SourceFacts *f, XrHirDefId definition) {
    static const XrHirDefinition none = {.module = UINT32_MAX};
    return definition ? &f->view->definitions[definition - 1] : &none;
}
static const XrHirNode *facts_node(const SourceFacts *f, XrHirId node) {
    static const XrHirNode none = {0};
    return node ? &f->view->nodes[node - 1] : &none;
}
static XrHirId facts_child(const SourceFacts *f, XrHirId node, uint32_t at) {
    const XrHirNode *row = facts_node(f, node);
    return at < row->count ? f->view->links[row->first + at] : 0;
}
/* The child as the source writes it. */
static XrHirId facts_written_child(const SourceFacts *f, XrHirId node, uint32_t at) {
    XrHirId child = facts_child(f, node, at);
    while (facts_node(f, child)->kind == XR_HIR_NODE_CONVERT) child = facts_child(f, child, 0);
    return child;
}
static const XrHirSignature *facts_signature(const SourceFacts *f, XrHirDefId definition) {
    static const XrHirSignature none = {0};
    const uint32_t row = facts_def(f, definition)->signature;
    return row ? &f->view->signatures[row - 1] : &none;
}
static const XrHirMemberName *facts_member(const SourceFacts *f, uint32_t row) {
    return row ? &f->view->members[row - 1] : NULL;
}
static const char *facts_text(const SourceFacts *f, XrHirTextId text) {
    return text ? f->bytes + f->view->texts[text - 1].offset : NULL;
}
static uint32_t facts_text_length(const SourceFacts *f, XrHirTextId text) {
    return text ? f->view->texts[text - 1].length : 0;
}
/* What a definition stands for once imports and aliases of names are followed. */
static XrHirDefId facts_subject(const SourceFacts *f, XrHirDefId definition) {
    for (uint32_t step = 0; facts_def(f, definition)->target && step < 64; ++step)
        definition = facts_def(f, definition)->target;
    return definition;
}
/* The declaration that a name leads to. An alias is one, and only what an
 * import stands for is elsewhere. */
static XrHirDefId facts_meaning(const SourceFacts *f, XrHirDefId definition) {
    for (uint32_t step = 0; facts_def(f, definition)->kind == XR_HIR_DEF_IMPORT && facts_def(f, definition)->target && step < 64; ++step)
        definition = facts_def(f, definition)->target;
    return definition;
}
/* A module whose text the user can look at, as opposed to one that is there
 * without its text or that the compiler wrote. */
static bool facts_has_text(const SourceFacts *f, uint32_t module) {
    return module < f->view->module_count && f->view->modules[module].root && !f->inputs[module].generated;
}
static bool facts_is_type(uint32_t kind) {
    return (kind >= XR_HIR_DEF_CLASS && kind <= XR_HIR_DEF_INTERFACE) || kind == XR_HIR_DEF_ALIAS;
}
static bool facts_is_callable(uint32_t kind) {
    return kind == XR_HIR_DEF_FUNCTION || kind == XR_HIR_DEF_METHOD || kind == XR_HIR_DEF_CONSTRUCTOR;
}

static XrXirSourceRange facts_name_at(uint32_t module, uint32_t line, uint32_t column, uint32_t length) {
    if (!line || !column || !length) return (XrXirSourceRange){.module = module};
    return (XrXirSourceRange){module, (int)line, (int)column, (int)line, (int)(column + length)};
}

#include "xxir_tree_facts_types.inc.c"
#include "xxir_tree_facts_language.inc.c"
#include "xxir_tree_facts_declarations.inc.c"
#include "xxir_tree_facts_references.inc.c"
#include "xxir_tree_facts_calls.inc.c"
#include "xxir_tree_facts_relations.inc.c"
#include "xxir_tree_facts_offers.inc.c"

/* ---- All of it ---- */

static void facts_scratch(SourceFacts *f) {
    const XrHirTreeView *view = f->view;
    f->ids = xir_compile_calloc(f->context, (size_t)view->definition_count + 1, sizeof(*f->ids), &f->status);
    f->interfaces = xir_compile_calloc(f->context, (size_t)view->definition_count + 1, sizeof(*f->interfaces), &f->status);
    f->closures = xir_compile_calloc(f->context, (size_t)view->definition_count + 1, sizeof(*f->closures), &f->status);
    f->parents = xir_compile_calloc(f->context, (size_t)view->node_count + 1, sizeof(*f->parents), &f->status);
    f->slots = xir_compile_calloc(f->context, (size_t)view->node_count + 1, sizeof(*f->slots), &f->status);
    f->functions = xir_compile_calloc(f->context, (size_t)view->node_count + 1, sizeof(*f->functions), &f->status);
    f->named = xir_compile_calloc(f->context, (size_t)view->node_count + 1, sizeof(*f->named), &f->status);
    f->expressed = xir_compile_calloc(f->context, (size_t)view->type_count + 1, sizeof(*f->expressed), &f->status);
    char *bytes = xr_xir_source_snapshot_allocate(f->snapshot, view->byte_count, 1, &f->status);
    if (bytes) memcpy(bytes, view->bytes, view->byte_count);
    f->bytes = bytes;
}

static void facts_release(SourceFacts *f) {
    FactRows *const tables[] = {&f->modules, &f->origins, &f->declarations, &f->syntax, &f->references, &f->markers,
        &f->calls, &f->unresolved, &f->relations, &f->unread, &f->offers};
    for (size_t i = 0; i < XR_COUNTOF(tables); ++i) xr_compile_resources_free(tables[i]->rows);
    xr_compile_resources_free(f->ids);
    xr_compile_resources_free(f->interfaces);
    xr_compile_resources_free(f->closures);
    xr_compile_resources_free(f->parents);
    xr_compile_resources_free(f->slots);
    xr_compile_resources_free(f->functions);
    xr_compile_resources_free(f->named);
    xr_compile_resources_free(f->expressed);
}

static void facts_modules(SourceFacts *f) {
    for (uint32_t m = 0; m < f->view->module_count; ++m) {
        XrXirSourceQueryModule *row = facts_row(f, &f->modules, sizeof(*row));
        if (!row) return;
        const XrXirSourceQueryModule *given = &f->inputs[m].row;
        *row = (XrXirSourceQueryModule){facts_copy_text(f, given->identity), facts_copy_text(f, given->path),
            given->fingerprint};
        for (uint32_t u = 0; u < f->inputs[m].unread_count; ++u) {
            XrXirSourceRange *part = facts_row(f, &f->unread, sizeof(*part));
            if (!part) return;
            *part = f->inputs[m].unread[u];
        }
    }
}

/* Every table is complete, and the snapshot takes it over. */
static void facts_finish(SourceFacts *f) {
    XrXirSourceSnapshot *s = f->snapshot;
    const uint32_t count = f->declarations.count;
    s->view.modules = facts_publish(f, &f->modules, sizeof(XrXirSourceQueryModule));
    s->view.module_count = f->modules.count;
    s->view.declarations = facts_publish(f, &f->declarations, sizeof(XrXirSourceDeclaration));
    s->view.declaration_count = count;
    s->view.references = facts_publish(f, &f->references, sizeof(XrXirSourceReference));
    s->view.reference_count = f->references.count;
    s->syntax.declarations = facts_publish(f, &f->syntax, sizeof(XrXirSourceDeclarationSyntax));
    s->syntax.declaration_count = count;
    XrXirSourceRange *selections = xr_xir_source_snapshot_allocate(s, f->references.count, sizeof(*selections), &f->status);
    for (uint32_t r = 0; selections && r < f->references.count; ++r) selections[r] = s->view.references[r].range;
    s->syntax.references = selections;
    s->syntax.reference_count = f->references.count;
    s->syntax.markers = facts_publish(f, &f->markers, sizeof(XrXirSourceMarker));
    s->syntax.marker_count = f->markers.count;
    s->calls.items = facts_publish(f, &f->calls, sizeof(XrXirSourceCall));
    s->calls.count = f->calls.count;
    s->calls.functions = facts_function_ranges(f);
    s->calls.declaration_count = count;
    s->type_facts = (XrXirSourceTypeFacts){.declarations = facts_type_rows(f), .declaration_count = count,
        .relations = facts_publish(f, &f->relations, sizeof(XrXirSourceRelation)), .relation_count = f->relations.count,
        .unresolved = facts_publish(f, &f->unresolved, sizeof(XrXirSourceUnresolved)),
        .unresolved_count = f->unresolved.count,
        .unread = facts_publish(f, &f->unread, sizeof(XrXirSourceRange)), .unread_count = f->unread.count};
    s->offers = (XrXirSourceOffers){facts_publish(f, &f->offers, sizeof(XrXirSourceOffer)), f->offers.count};
    s->offers_ready = true;
    s->syntax_ready = s->calls_ready = s->type_facts_ready = true;
}

XR_FUNC XrXirStatus xr_xir_tree_facts_build(const XrXirCompileContext *context, const XrHirTreeView *view,
    const XrXirTreeFactsModule *modules, XrXirSourceSnapshot **output) {
    if (!xir_compile_context_valid(context) || !view || !view->pool || !output || *output ||
        (view->module_count && !modules)) return XR_XIR_BAD_STRUCTURE;
    SourceFacts facts = {.view = view, .inputs = modules, .context = context};
    SourceFacts *f = &facts;
    f->snapshot = xir_compile_calloc(context, 1, sizeof(*f->snapshot), &f->status);
    if (!f->snapshot) return f->status;
    f->snapshot->context = *context;
    facts_scratch(f);
    if (facts_ok(f)) {
        facts_modules(f);
        facts_types(f);
        facts_place_nodes(f);
        facts_declare_all(f);
        facts_references(f);
        facts_calls(f);
        facts_offers(f);
        facts_fill_declarations(f);
        facts_relations(f);
    }
    if (facts_ok(f)) facts_finish(f);
    facts_release(f);
    if (facts_ok(f)) *output = f->snapshot;
    else xr_xir_compile_source_snapshot_free(f->snapshot);
    return f->status;
}
