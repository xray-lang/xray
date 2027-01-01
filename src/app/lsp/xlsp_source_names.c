/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_names.c - Number the declarations of all programs by their names
 */
#include "xlsp_source_names.h"
#include "xlsp_source_snapshot_internal.h"
#include "../../base/xchecks.h"
#include "../../base/xhash.h"
#include "../../types/xcompile_memory.h"
#include <string.h>

/* One declaration of the texts, which every program with its module has. */
typedef struct NameRow {
    XlspSourceNamed first;
    size_t program; // The last one that has it
    size_t above;   // An earlier row of the same name; the first is its own
    uint32_t hash;
} NameRow;
struct XlspSourceNames {
    XrCompileResources *resources;
    const XlspSourceBindings *bindings;
    XrCompileRequestControl *control;
    size_t **rows_of; // Of each program, for each of its declarations
    NameRow *rows;
    size_t count, capacity;
    size_t *table;    // Rows by hash, counted from one
    size_t table_size;
};

static const XrXirSourceDeclaration *name_declaration(const XlspSourceNames *names, XlspSourceNamed named) {
    return &xlsp_source_bindings_view(names->bindings, named.program)->declarations[named.declaration - 1];
}
XR_FUNC size_t xlsp_source_names_document(const XlspSourceNames *names, XlspSourceNamed named) {
    return xlsp_source_bindings_document(names->bindings, named.program, name_declaration(names, named)->range.module);
}
static XrXirStatus name_poll(const XlspSourceNames *names) {
    return names->control ? xir_compile_resource_status(xr_compile_request_control_poll(names->control)) : XR_XIR_OK;
}

// ---------------------------------------------------------------------------
// Rows
// ---------------------------------------------------------------------------

static uint32_t name_hash_text(uint32_t hash, const char *text) {
    return text ? xr_hash_bytes_update(hash, text, strlen(text) + 1) : hash;
}
static uint32_t name_hash(const XlspSourceNames *names, XlspSourceNamed named) {
    const XrXirSourceDeclaration *d = name_declaration(names, named);
    const int place[3] = {d->range.line, d->range.column, (int)d->kind};
    const uint32_t hash = name_hash_text(xr_hash_bytes(place, sizeof(place)), d->name);
    return name_hash_text(hash, xlsp_source_bindings_view(names->bindings, named.program)->modules[d->range.module].identity);
}
static bool name_same_text(const char *a, const char *b) {
    return a && b ? !strcmp(a, b) : a == b;
}
static bool name_same(const XlspSourceNames *names, XlspSourceNamed left, XlspSourceNamed right) {
    const XrXirSourceDeclaration *a = name_declaration(names, left), *b = name_declaration(names, right);
    if (a->range.line != b->range.line || a->range.column != b->range.column || a->range.end_line != b->range.end_line ||
        a->range.end_column != b->range.end_column || a->kind != b->kind || a->native_identity != b->native_identity ||
        !name_same_text(a->name, b->name)) return false;
    const XrXirSourceQueryModule *home = &xlsp_source_bindings_view(names->bindings, left.program)->modules[a->range.module];
    const XrXirSourceQueryModule *other = &xlsp_source_bindings_view(names->bindings, right.program)->modules[b->range.module];
    return name_same_text(home->identity, other->identity) &&
        (xlsp_source_path_equal(home->path, other->path) || (!home->path && !other->path));
}
static void name_table_put(XlspSourceNames *names, size_t row) {
    size_t at = names->rows[row].hash & (names->table_size - 1);
    while (names->table[at]) at = (at + 1) & (names->table_size - 1);
    names->table[at] = row + 1;
}
/* The table has twice the places of the rows, and so a search always ends. */
static XrXirStatus name_grow(XlspSourceNames *names) {
    const size_t capacity = names->capacity ? names->capacity * 2 : 1024;
    if (capacity > SIZE_MAX / 2 / sizeof(*names->rows)) return XR_XIR_BUDGET;
    size_t *table = NULL;
    XrXirStatus status = xir_compile_resource_status(
        xr_compile_resources_resize(names->resources, (void **)&names->rows, capacity * sizeof(*names->rows)));
    if (status == XR_XIR_OK)
        status = xir_compile_resource_status(
            xr_compile_resources_calloc(names->resources, capacity * 2, sizeof(*table), (void **)&table));
    if (status != XR_XIR_OK) return status;
    xr_compile_resources_free(names->table);
    names->table = table;
    names->table_size = capacity * 2;
    names->capacity = capacity;
    for (size_t i = 0; i < names->count; ++i) name_table_put(names, i);
    return XR_XIR_OK;
}
/* A program can have several declarations at the place of one word. They keep
 * their order, and the second of one program is the second of the others. */
static XrXirStatus name_row(XlspSourceNames *names, XlspSourceNamed named, size_t *output) {
    const uint32_t hash = name_hash(names, named);
    for (size_t at = hash & (names->table_size - 1); names->table_size && names->table[at];
         at = (at + 1) & (names->table_size - 1)) {
        NameRow *row = &names->rows[names->table[at] - 1];
        if (row->hash != hash || row->program == named.program || !name_same(names, row->first, named)) continue;
        row->program = named.program;
        *output = names->table[at] - 1;
        return XR_XIR_OK;
    }
    if (names->count == names->capacity) {
        XrXirStatus status = name_grow(names);
        if (status != XR_XIR_OK) return status;
    }
    *output = names->count;
    names->rows[names->count] = (NameRow){named, named.program, names->count, hash};
    name_table_put(names, names->count++);
    return XR_XIR_OK;
}
static XrXirStatus name_rows(XlspSourceNames *names, size_t program) {
    const uint32_t count = xlsp_source_bindings_view(names->bindings, program)->declaration_count;
    size_t **rows = &names->rows_of[program];
    XrXirStatus status = xir_compile_resource_status(
        xr_compile_resources_calloc(names->resources, count ? count : 1, sizeof(**rows), (void **)rows));
    if (status == XR_XIR_OK) status = name_poll(names);
    for (uint32_t i = 0; i < count && status == XR_XIR_OK; ++i)
        status = name_row(names, (XlspSourceNamed){program, i + 1}, &(*rows)[i]);
    return status;
}

// ---------------------------------------------------------------------------
// Names
// ---------------------------------------------------------------------------

static size_t name_top(const XlspSourceNames *names, size_t row) {
    while (names->rows[row].above != row) row = names->rows[row].above;
    return row;
}
static size_t name_below(XlspSourceNames *names, size_t row) {
    const size_t top = name_top(names, row);
    while (row != top) {
        const size_t next = names->rows[row].above;
        names->rows[row].above = top;
        row = next;
    }
    return top;
}
/* A type above a type is another name; only their members are shared. What the
 * library promises is the same for types that have nothing to do with each other. */
static void name_relate(XlspSourceNames *names, size_t program) {
    const XrXirSourceTypeFacts *facts = xlsp_source_bindings_types(names->bindings, program);
    for (uint32_t i = 0; i < facts->relation_count; ++i) {
        const XlspSourceNamed from = {program, facts->relations[i].from}, to = {program, facts->relations[i].to};
        if (name_declaration(names, from)->kind == XR_XIR_SOURCE_TYPE || xlsp_source_names_document(names, from) == SIZE_MAX ||
            xlsp_source_names_document(names, to) == SIZE_MAX) continue;
        const size_t a = name_below(names, names->rows_of[program][from.declaration - 1]);
        const size_t b = name_below(names, names->rows_of[program][to.declaration - 1]);
        if (a < b) names->rows[b].above = a;
        else names->rows[a].above = b;
    }
}
XR_FUNC XrXirStatus xlsp_source_names_build(XrCompileResources *resources, const XlspSourceBindings *bindings,
    XrCompileRequestControl *control, XlspSourceNames **output) {
    if (!resources || !bindings || !output || *output) return XR_XIR_BAD_STRUCTURE;
    const size_t programs = xlsp_source_bindings_count(bindings);
    XlspSourceNames *names = NULL;
    XrXirStatus status = xir_compile_resource_status(xr_compile_resources_calloc(resources, 1, sizeof(*names), (void **)&names));
    if (status != XR_XIR_OK) return status;
    *names = (XlspSourceNames){.resources = resources, .bindings = bindings, .control = control};
    status = xir_compile_resource_status(
        xr_compile_resources_calloc(resources, programs ? programs : 1, sizeof(*names->rows_of), (void **)&names->rows_of));
    for (size_t p = 0; p < programs && status == XR_XIR_OK; ++p) status = name_rows(names, p);
    for (size_t p = 0; p < programs && status == XR_XIR_OK; ++p) name_relate(names, p);
    if (status == XR_XIR_OK) *output = names;
    else xlsp_source_names_free(names);
    return status;
}
XR_FUNC void xlsp_source_names_free(XlspSourceNames *names) {
    if (!names) return;
    for (size_t p = 0; names->rows_of && p < xlsp_source_bindings_count(names->bindings); ++p)
        xr_compile_resources_free(names->rows_of[p]);
    xr_compile_resources_free(names->rows_of);
    xr_compile_resources_free(names->rows);
    xr_compile_resources_free(names->table);
    xr_compile_resources_free(names);
}
XR_FUNC size_t xlsp_source_names_count(const XlspSourceNames *names) {
    return names->count;
}
XR_FUNC size_t xlsp_source_names_of(const XlspSourceNames *names, XlspSourceNamed named) {
    return named.declaration ? name_top(names, names->rows_of[named.program][named.declaration - 1]) : SIZE_MAX;
}
XR_FUNC XlspSourceNamed xlsp_source_names_outside(const XlspSourceNames *names, size_t name) {
    for (size_t p = 0; p < xlsp_source_bindings_count(names->bindings); ++p) {
        const XrXirSourceTypeFacts *facts = xlsp_source_bindings_types(names->bindings, p);
        for (uint32_t i = 0; i < facts->relation_count; ++i) {
            const XlspSourceNamed from = {p, facts->relations[i].from}, to = {p, facts->relations[i].to};
            if (xlsp_source_names_of(names, from) == name && name_declaration(names, from)->kind != XR_XIR_SOURCE_TYPE &&
                xlsp_source_names_document(names, from) != SIZE_MAX && xlsp_source_names_document(names, to) == SIZE_MAX) return to;
        }
    }
    return (XlspSourceNamed){0};
}

// ---------------------------------------------------------------------------
// The name at a place
// ---------------------------------------------------------------------------

static bool name_under(XrXirSourceRange range, const XlspSourceCursor *cursor) {
    return range.line == cursor->line && range.end_line == range.line && cursor->column >= range.column &&
        cursor->column < range.end_column;
}
/* One more meaning of the place: the second one must be the same. */
static XrXirStatus name_choose(uint32_t declaration, uint32_t *chosen) {
    if (*chosen && *chosen != declaration) return XR_XIR_UNSUPPORTED;
    *chosen = declaration;
    return XR_XIR_OK;
}
static bool name_same_range(XrXirSourceRange a, XrXirSourceRange b) {
    return a.module == b.module && a.line == b.line && a.column == b.column && a.end_line == b.end_line &&
        a.end_column == b.end_column;
}
XR_FUNC uint32_t xlsp_source_shared_word(const XrXirSourceSyntaxView *syntax, XrXirSourceRange range, bool *pattern) {
    for (uint32_t i = 0; i < syntax->marker_count; ++i) {
        const XrXirSourceMarker *marker = &syntax->markers[i];
        *pattern = marker->role == XR_XIR_SOURCE_MARKER_PATTERN_FIELD_BINDING;
        if ((*pattern || marker->role == XR_XIR_SOURCE_MARKER_IMPORT_BINDING) && name_same_range(marker->range, range))
            return marker->declaration;
    }
    *pattern = false;
    return 0;
}
static XrXirStatus name_in_module(const XrXirSourceView *view, const XrXirSourceSyntaxView *syntax, uint32_t module,
    const XlspSourceCursor *cursor, uint32_t *chosen) {
    XrXirStatus status = XR_XIR_OK;
    uint32_t local = 0;
    bool pattern = false;
    for (uint32_t i = 0; i < view->declaration_count && status == XR_XIR_OK; ++i) {
        const XrXirSourceRange range = syntax->declarations[i].name;
        if (range.module != module || syntax->declarations[i].role == XR_XIR_SOURCE_SYNTAX_NONE ||
            !name_under(range, cursor)) continue;
        local = xlsp_source_shared_word(syntax, range, &pattern);
        if (local != i + 1) status = name_choose(i + 1, chosen);
    }
    for (uint32_t i = 0; i < view->reference_count && status == XR_XIR_OK; ++i) {
        const XrXirSourceRange range = syntax->references[i];
        if (range.module != module || !name_under(range, cursor)) continue;
        const uint32_t named = xlsp_source_named(view, &view->references[i]);
        if (named != local) status = name_choose(named, chosen);
    }
    /* `import io` takes over a module, which has no name of its own. */
    if (!*chosen) *chosen = local;
    return status;
}
/* Every program reads the same text, and the first one with it will do. */
XR_FUNC XrXirStatus xlsp_source_names_at(const XlspSourceNames *names, size_t document, XrLspPosition position,
    XlspSourceNamed *output) {
    const XlspSourceBindings *bindings = names->bindings;
    XlspSourceCursor cursor;
    XrXirStatus status = xlsp_source_bindings_cursor(bindings, document, position, &cursor);
    if (status != XR_XIR_OK) return status;
    for (size_t p = 0; p < xlsp_source_bindings_count(bindings); ++p) {
        const XrXirSourceView *view = xlsp_source_bindings_view(bindings, p);
        for (uint32_t m = 0; m < view->module_count; ++m) {
            if (xlsp_source_bindings_document(bindings, p, m) != document) continue;
            XlspSourceNamed found = {p, 0};
            status = name_in_module(view, xlsp_source_bindings_syntax(bindings, p), m, &cursor, &found.declaration);
            if (status != XR_XIR_OK) return status;
            if (!found.declaration) return XR_XIR_UNRESOLVED;
            *output = found;
            return XR_XIR_OK;
        }
    }
    return XR_XIR_UNRESOLVED;
}

// ---------------------------------------------------------------------------
// Places
// ---------------------------------------------------------------------------

static uint32_t name_behind(const XrXirSourceView *view, uint32_t id) {
    for (uint32_t n = 0; n < view->declaration_count && id; ++n) {
        const uint32_t next = view->declarations[id - 1].target;
        if (!next || next == id) return id;
        id = next;
    }
    return 0;
}
XR_FUNC XlspSourceNamed xlsp_source_names_target(const XlspSourceNames *names, XlspSourceNamed named) {
    const XrXirSourceView *view = xlsp_source_bindings_view(names->bindings, named.program);
    return (XlspSourceNamed){named.program, name_behind(view, named.declaration)};
}
/* `Box(1)` names the class and runs its constructor: a place of both. */
static void name_meant(const XlspSourceNames *names, size_t program, const XrXirSourceReference *r, XlspSourceNamed means[2]) {
    const XrXirSourceView *view = xlsp_source_bindings_view(names->bindings, program);
    means[0] = (XlspSourceNamed){program, name_behind(view, xlsp_source_named(view, r))};
    means[1] = (XlspSourceNamed){program, name_behind(view, r->target ? r->target : r->declaration)};
}
static XlspSourceNamed name_met(const XlspSourceNames *names, size_t name, size_t program, const XrXirSourceReference *r,
    bool behind_imports) {
    XlspSourceNamed means[2] = {{program, xlsp_source_named(xlsp_source_bindings_view(names->bindings, program), r)}, {0}};
    if (behind_imports) name_meant(names, program, r, means);
    for (int i = 0; i < 2; ++i) if (xlsp_source_names_of(names, means[i]) == name) return means[i];
    return (XlspSourceNamed){0};
}
XR_FUNC XrXirStatus xlsp_source_names_references(const XlspSourceNames *names, XlspSourceReferenceFn place, void *owner) {
    XrXirStatus status = XR_XIR_OK;
    for (size_t p = 0; p < xlsp_source_bindings_count(names->bindings) && status == XR_XIR_OK; ++p) {
        const XrXirSourceView *view = xlsp_source_bindings_view(names->bindings, p);
        const XrXirSourceSyntaxView *syntax = xlsp_source_bindings_syntax(names->bindings, p);
        status = name_poll(names);
        for (uint32_t i = 0; i < view->reference_count && status == XR_XIR_OK; ++i) {
            XlspSourceNamed means[2];
            if (syntax->references[i].line <= 0) continue;
            name_meant(names, p, &view->references[i], means);
            const size_t first = xlsp_source_names_of(names, means[0]), second = xlsp_source_names_of(names, means[1]);
            const XrXirSourceAccess access = view->references[i].access;
            if (first != SIZE_MAX)
                status = place(owner, &(XlspSourcePlace){means[0], syntax->references[i], access, false}, first);
            if (second != SIZE_MAX && second != first && status == XR_XIR_OK)
                status = place(owner, &(XlspSourcePlace){means[1], syntax->references[i], access, false}, second);
        }
    }
    return status;
}
/* What the compiler made has no range, as the field that a default supplies. */
static XrXirStatus name_places(const XlspSourceNames *names, size_t name, size_t program, bool behind_imports,
    XlspSourcePlaceFn place, void *owner) {
    const XrXirSourceView *view = xlsp_source_bindings_view(names->bindings, program);
    const XrXirSourceSyntaxView *syntax = xlsp_source_bindings_syntax(names->bindings, program);
    XrXirStatus status = name_poll(names);
    for (uint32_t i = 0; i < view->declaration_count && status == XR_XIR_OK; ++i) {
        const XrXirSourceDeclarationSyntax *fact = &syntax->declarations[i];
        const XlspSourceNamed named = {program, i + 1};
        if (fact->role == XR_XIR_SOURCE_SYNTAX_NONE || fact->name.line <= 0 || xlsp_source_names_of(names, named) != name)
            continue;
        status = place(owner, &(XlspSourcePlace){named, fact->name, XR_XIR_SOURCE_WRITE, true});
    }
    for (uint32_t i = 0; i < view->reference_count && status == XR_XIR_OK; ++i) {
        const XrXirSourceReference *r = &view->references[i];
        const XrXirSourceRange range = syntax->references[i];
        const XlspSourceNamed met = range.line > 0 ? name_met(names, name, program, r, behind_imports) : (XlspSourceNamed){0};
        if (met.declaration) status = place(owner, &(XlspSourcePlace){met, range, r->access, false});
    }
    return status;
}
XR_FUNC XrXirStatus xlsp_source_names_places(const XlspSourceNames *names, size_t name, bool behind_imports,
    XlspSourcePlaceFn place, void *owner) {
    XR_DCHECK(name < names->count, "the name is one of them");
    XrXirStatus status = XR_XIR_OK;
    for (size_t p = 0; p < xlsp_source_bindings_count(names->bindings) && status == XR_XIR_OK; ++p)
        status = name_places(names, name, p, behind_imports, place, owner);
    return status;
}
