/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_lenses.c - Count the references to all names of a file at once
 */
#include "xlsp_source_lenses.h"
#include "xlsp_index_json.h"
#include "xlsp_source_snapshot_internal.h"
#include "../../types/xcompile_memory.h"
#include "../../types/xty_pool.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct LensRow {
    size_t name;
    XrXirSourceRange source;
    XrLspRange range;
} LensRow;
/* Several programs may have the file with the place. */
typedef struct LensSite {
    size_t name, document;
    int line, column;
} LensSite;
typedef struct LensWork {
    const XlspSourceLenses *lenses;
    bool *asked;      // Of each name
    uint32_t *counts; // Of each name
    LensRow *rows;
    size_t row_count, row_capacity;
    LensSite *sites;
    size_t site_count, site_capacity;
} LensWork;

/* Library functions that the runtime implements count as functions. */
static bool lens_eligible(const XrXirTreeFactsView *view, const XrXirTreeFactsDeclaration *d) {
    if (d->kind == XR_XIR_SOURCE_FUNCTION) return true;
    if (d->kind == XR_XIR_SOURCE_INTRINSIC) return d->signature && *d->signature;
    if (d->kind != XR_XIR_SOURCE_TYPE || !d->type.known) return false;
    const XrXirTypeNode *node = xr_xir_type_node(view->types, d->type.type);
    const XrXirNominalTable *nominals = view->types->nominals;
    if (!node || node->kind != XR_XIR_TYPE_NOMINAL || !nominals || node->nominal.declaration >= nominals->count) return false;
    const uint32_t kind = nominals->declarations[node->nominal.declaration].kind;
    return kind == XR_XIR_NOMINAL_CLASS || kind == XR_XIR_NOMINAL_STRUCT;
}
/* A name that the compiler made has other bytes at its place, or none. */
static bool lens_written(const XlspSourceLenses *lenses, const char *name, XrXirSourceRange range) {
    const XlspSourceDocument *text = &lenses->corpus->documents[lenses->corpus->entry];
    const size_t length = name ? strlen(name) : 0;
    size_t offset = 0;
    return length && range.end_line == range.line && length == (size_t)(range.end_column - range.column) &&
        xlsp_source_bindings_offset(lenses->bindings, lenses->corpus->entry, range, &offset) == XR_XIR_OK &&
        length <= text->length - offset && !memcmp(text->text + offset, name, length);
}
/* Whether the declaration of the program gets a lens in the file in question. */
static bool lens_shown(const XlspSourceLenses *lenses, XlspSourceNamed named) {
    const XrXirTreeFactsView *view = xlsp_source_bindings_view(lenses->bindings, named.program);
    const XrXirTreeFactsDeclaration *d = &view->declarations[named.declaration - 1];
    const XrXirSourceDeclarationSyntax *fact =
        &xlsp_source_bindings_syntax(lenses->bindings, named.program)->declarations[named.declaration - 1];
    return xlsp_source_bindings_document(lenses->bindings, named.program, d->range.module) == lenses->corpus->entry &&
        (fact->role == XR_XIR_SOURCE_SYNTAX_NAME || fact->role == XR_XIR_SOURCE_SYNTAX_METHOD) && lens_eligible(view, d) &&
        lens_written(lenses, d->name, fact->name);
}
XR_FUNC void xlsp_source_lenses_names(const XlspSourceLenses *lenses, bool *names) {
    for (size_t p = 0; p < xlsp_source_bindings_count(lenses->bindings); ++p) {
        const uint32_t count = xlsp_source_bindings_view(lenses->bindings, p)->declaration_count;
        for (uint32_t i = 1; i <= count; ++i) {
            const XlspSourceNamed named = {p, i};
            if (lens_shown(lenses, named)) names[xlsp_source_names_of(lenses->names, named)] = true;
        }
    }
}

static XrXirStatus lens_room(LensWork *w, void **items, size_t count, size_t *capacity, size_t size) {
    if (count < *capacity) return XR_XIR_OK;
    const size_t next = *capacity ? *capacity * 2 : 64;
    if (next > SIZE_MAX / size) return XR_XIR_BUDGET;
    XrXirStatus status = xir_compile_resource_status(xr_compile_resources_resize(w->lenses->resources, items, next * size));
    if (status == XR_XIR_OK) *capacity = next;
    return status;
}
static XrXirStatus lens_rows(LensWork *w, size_t program) {
    const XlspSourceLenses *lenses = w->lenses;
    const XrXirSourceSyntaxView *syntax = xlsp_source_bindings_syntax(lenses->bindings, program);
    const uint32_t count = xlsp_source_bindings_view(lenses->bindings, program)->declaration_count;
    XrXirStatus status = XR_XIR_OK;
    for (uint32_t i = 1; i <= count && status == XR_XIR_OK; ++i) {
        const XlspSourceNamed named = {program, i};
        if (!lens_shown(lenses, named)) continue;
        LensRow row = {.name = xlsp_source_names_of(lenses->names, named), .source = syntax->declarations[i - 1].name};
        status = xlsp_source_bindings_range(lenses->bindings, lenses->corpus->entry, row.source, &row.range);
        if (status == XR_XIR_OK) status = lens_room(w, (void **)&w->rows, w->row_count, &w->row_capacity, sizeof(row));
        if (status != XR_XIR_OK) break;
        w->asked[row.name] = true;
        w->rows[w->row_count++] = row;
    }
    return status;
}
static XrXirStatus lens_site(void *owner, const XlspSourcePlace *place, size_t name) {
    LensWork *w = owner;
    const size_t document = xlsp_source_bindings_document(w->lenses->bindings, place->means.program, place->range.module);
    if (document == SIZE_MAX || !w->asked[name]) return XR_XIR_OK;
    XrXirStatus status = lens_room(w, (void **)&w->sites, w->site_count, &w->site_capacity, sizeof(*w->sites));
    if (status == XR_XIR_OK)
        w->sites[w->site_count++] = (LensSite){name, document, place->range.line, place->range.column};
    return status;
}
static int lens_site_order(const void *left, const void *right) {
    const LensSite *a = left, *b = right;
    if (a->name != b->name) return a->name < b->name ? -1 : 1;
    if (a->document != b->document) return a->document < b->document ? -1 : 1;
    if (a->line != b->line) return a->line < b->line ? -1 : 1;
    return (a->column > b->column) - (a->column < b->column);
}
static int lens_row_order(const void *left, const void *right) {
    const LensRow *a = left, *b = right;
    if (a->source.line != b->source.line) return a->source.line < b->source.line ? -1 : 1;
    return (a->source.column > b->source.column) - (a->source.column < b->source.column);
}
static XrXirStatus lens_collect(LensWork *w) {
    const XlspSourceLenses *lenses = w->lenses;
    const size_t names = xlsp_source_names_count(lenses->names);
    XrXirStatus status = xir_compile_resource_status(
        xr_compile_resources_calloc(lenses->resources, names + 1, sizeof(*w->asked), (void **)&w->asked));
    if (status == XR_XIR_OK)
        status = xir_compile_resource_status(
            xr_compile_resources_calloc(lenses->resources, names + 1, sizeof(*w->counts), (void **)&w->counts));
    const size_t programs = xlsp_source_bindings_count(lenses->bindings);
    for (size_t p = 0; p < programs && status == XR_XIR_OK; ++p) status = lens_rows(w, p);
    if (status == XR_XIR_OK) status = xlsp_source_names_references(lenses->names, lens_site, w);
    if (status != XR_XIR_OK) return status;
    if (w->site_count) qsort(w->sites, w->site_count, sizeof(*w->sites), lens_site_order);
    for (size_t i = 0; i < w->site_count; ++i)
        if (!i || lens_site_order(&w->sites[i - 1], &w->sites[i])) ++w->counts[w->sites[i].name];
    if (w->row_count) qsort(w->rows, w->row_count, sizeof(*w->rows), lens_row_order);
    return XR_XIR_OK;
}

static XrJsonValue *lens_command(uint32_t count) {
    char title[64];
    snprintf(title, sizeof(title), "%u reference%s", count, count == 1 ? "" : "s");
    XrJsonValue *command = xjson_new_object();
    if (command && index_json_member(command, "title", xjson_new_string(title)) &&
        index_json_member(command, "command", xjson_new_string(""))) return command;
    xjson_free(command);
    return NULL;
}
static bool lens_push(XrJsonValue *list, XrLspRange range, uint32_t references) {
    XrJsonValue *lens = xjson_new_object();
    const int count = list->as.array.count;
    if (lens && index_json_member(lens, "range", index_json_range(range)) &&
        index_json_member(lens, "command", lens_command(references))) xjson_array_push(list, lens);
    if (list->as.array.count == count + 1) return true;
    xjson_free(lens);
    return false;
}
XR_FUNC XrXirStatus xlsp_source_lenses_json(const XlspSourceLenses *lenses, XrJsonValue **output) {
    LensWork w = {.lenses = lenses};
    XrJsonValue *list = xjson_new_array();
    XrXirStatus status = list ? lens_collect(&w) : XR_XIR_OUT_OF_MEMORY;
    for (size_t i = 0; i < w.row_count && status == XR_XIR_OK; ++i) {
        if (i && !lens_row_order(&w.rows[i - 1], &w.rows[i])) continue;
        if (!lens_push(list, w.rows[i].range, w.counts[w.rows[i].name])) status = XR_XIR_OUT_OF_MEMORY;
    }
    xr_compile_resources_free(w.asked);
    xr_compile_resources_free(w.counts);
    xr_compile_resources_free(w.rows);
    xr_compile_resources_free(w.sites);
    if (status == XR_XIR_OK) *output = list;
    else xjson_free(list);
    return status;
}
