/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_binding_lenses.c - Complete CodeLens counts from Source bindings
 *
 * KEY CONCEPT:
 *   Published declaration and nominal kinds decide display eligibility, while
 *   resolved reference targets decide counts independently of semantic colors.
 */
#include "xlsp_source_binding_lenses.h"
#include "xlsp_source_snapshot_internal.h"
#include "../../base/xchecks.h"
#include "../../types/xcompile_memory.h"
#include "../../types/xty_pool.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct BindingLensRow {
    const char *name;
    XrXirSourceDeclarationKind kind;
    XrXirSourceRange source;
    XrLspRange range;
    uint32_t references;
} BindingLensRow;
/* One program sees a file once, but several programs may contain the file, and
 * one generic function may be checked several times. */
typedef struct BindingLensSite {
    size_t row, document;
    int line, column;
} BindingLensSite;
typedef struct BindingLenses {
    XrCompileResources *resources;
    const XlspSourceCorpus *corpus;
    const XlspSourceBindings *bindings;
    XrCompileRequestControl *control;
    BindingLensRow *rows;
    size_t row_count, row_capacity;
    BindingLensSite *sites;
    size_t site_count, site_capacity;
} BindingLenses;
/* What one program calls the documents and the declarations. */
typedef struct BindingLensProgram {
    const XrXirSourceView *view;
    const XrXirSourceSyntaxView *syntax;
    size_t *documents; // Of each module; the document count for the others
    size_t *rows;      // Of each declaration; SIZE_MAX for the others
} BindingLensProgram;

static bool binding_lens_range_same(XrXirSourceRange a, XrXirSourceRange b) {
    return a.line == b.line && a.column == b.column && a.end_line == b.end_line && a.end_column == b.end_column;
}
static XrXirStatus binding_lens_alloc(BindingLenses *w, size_t count, size_t size, void *out) {
    if (count > SIZE_MAX / size) return XR_XIR_BUDGET;
    return xir_compile_resource_status(xr_compile_resources_alloc(w->resources, count ? count * size : 1, out));
}
static XrXirStatus binding_lens_room(BindingLenses *w, void **items, size_t count, size_t *capacity, size_t size) {
    if (count < *capacity) return XR_XIR_OK;
    size_t next = *capacity ? *capacity * 2 : 64;
    if (next > SIZE_MAX / size) return XR_XIR_BUDGET;
    XrXirStatus status = xir_compile_resource_status(xr_compile_resources_resize(w->resources, items, next * size));
    if (status == XR_XIR_OK) *capacity = next;
    return status;
}
static XrXirStatus binding_lens_poll(const BindingLenses *w) {
    return w->control ? xir_compile_resource_status(xr_compile_request_control_poll(w->control)) : XR_XIR_OK;
}

/* Functions, classes and structures have a count; so do library functions that
 * the runtime implements. */
static bool binding_lens_eligible(const XrXirSourceView *view, const XrXirSourceDeclaration *d) {
    if (d->kind == XR_XIR_SOURCE_FUNCTION) return true;
    if (d->kind == XR_XIR_SOURCE_INTRINSIC) return d->signature && *d->signature;
    if (d->kind != XR_XIR_SOURCE_TYPE || !d->type.known) return false;
    const XrXirTypeNode *node = xr_xir_type_node(view->types, d->type.type);
    const XrXirNominalTable *nominals = view->types->nominals;
    if (!node || node->kind != XR_XIR_TYPE_NOMINAL || !nominals || node->nominal.declaration >= nominals->count) return false;
    uint32_t kind = nominals->declarations[node->nominal.declaration].kind;
    return kind == XR_XIR_NOMINAL_CLASS || kind == XR_XIR_NOMINAL_STRUCT;
}
static bool binding_lens_named(const XrXirSourceDeclarationSyntax *fact) {
    return fact->role == XR_XIR_SOURCE_SYNTAX_NAME || fact->role == XR_XIR_SOURCE_SYNTAX_METHOD;
}
/* A name that the compiler made has other bytes at its place, or none. */
static XrXirStatus binding_lens_written(BindingLenses *w, const XlspSourceDocument *text, BindingLensRow *row, bool *written) {
    size_t length = strlen(row->name), offset = 0;
    *written = false;
    if (row->source.end_line != row->source.line || length != (size_t)(row->source.end_column - row->source.column)) return XR_XIR_OK;
    XrXirStatus status = xlsp_source_bindings_offset(w->bindings, w->corpus->entry, row->source, &offset);
    if (status != XR_XIR_OK || length > text->length - offset || memcmp(text->text + offset, row->name, length)) return status;
    *written = true;
    return xlsp_source_bindings_range(w->bindings, w->corpus->entry, row->source, &row->range);
}
/* The row of a declaration in the document, which another program or another
 * instance may have brought already. */
static XrXirStatus binding_lens_row(BindingLenses *w, const XlspSourceDocument *text, BindingLensRow row, size_t *out) {
    for (size_t i = 0; i < w->row_count; ++i) {
        if (w->rows[i].kind != row.kind || !binding_lens_range_same(w->rows[i].source, row.source)) continue;
        *out = i;
        return XR_XIR_OK;
    }
    bool written = false;
    XrXirStatus status = binding_lens_written(w, text, &row, &written);
    if (status != XR_XIR_OK || !written) return status;
    status = binding_lens_room(w, (void **)&w->rows, w->row_count, &w->row_capacity, sizeof(row));
    if (status != XR_XIR_OK) return status;
    *out = w->row_count;
    w->rows[w->row_count++] = row;
    return XR_XIR_OK;
}
static XrXirStatus binding_lens_open(BindingLenses *w, const XlspSourceDocument *text, size_t root, BindingLensProgram *p) {
    p->view = xlsp_source_bindings_view(w->bindings, root);
    p->syntax = xlsp_source_bindings_syntax(w->bindings, root);
    XrXirStatus status = binding_lens_alloc(w, p->view->module_count, sizeof(*p->documents), &p->documents);
    if (status == XR_XIR_OK) status = binding_lens_alloc(w, p->view->declaration_count, sizeof(*p->rows), &p->rows);
    for (uint32_t i = 0; i < p->view->module_count && status == XR_XIR_OK; ++i) {
        p->documents[i] = 0;
        while (p->documents[i] < w->corpus->count && !xlsp_source_path_equal(p->view->modules[i].path,
            xlsp_source_bindings_path(w->bindings, p->documents[i]))) ++p->documents[i];
    }
    for (uint32_t i = 0; i < p->view->declaration_count && status == XR_XIR_OK; ++i) {
        const XrXirSourceDeclaration *d = &p->view->declarations[i];
        const XrXirSourceDeclarationSyntax *fact = &p->syntax->declarations[i];
        p->rows[i] = SIZE_MAX;
        if (d->range.module >= p->view->module_count || p->documents[d->range.module] != w->corpus->entry || !d->name ||
            !binding_lens_named(fact) || !binding_lens_eligible(p->view, d)) continue;
        status = binding_lens_row(w, text, (BindingLensRow){.name = d->name, .kind = d->kind, .source = fact->name}, &p->rows[i]);
    }
    return status;
}
static uint32_t binding_lens_target(const XrXirSourceView *view, uint32_t id) {
    for (uint32_t n = 0; n < view->declaration_count && id && id <= view->declaration_count; ++n) {
        uint32_t next = view->declarations[id - 1].target;
        if (!next || next == id) return id;
        id = next;
    }
    return 0;
}
static XrXirStatus binding_lens_sites(BindingLenses *w, const BindingLensProgram *p) {
    for (uint32_t i = 0; i < p->view->reference_count; ++i) {
        const XrXirSourceReference *reference = &p->view->references[i];
        XrXirSourceRange range = p->syntax->references[i];
        if (range.line <= 0 || range.module >= p->view->module_count || p->documents[range.module] == w->corpus->count) continue;
        /* `Box(1)` runs the constructor and names the class: both have a place here. */
        const uint32_t runs = binding_lens_target(p->view, reference->target ? reference->target : reference->declaration);
        const uint32_t names = binding_lens_target(p->view, xlsp_source_named(p->view, reference));
        const uint32_t meant[2] = {runs, names == runs ? 0 : names};
        for (uint32_t m = 0; m < 2; ++m) {
            if (!meant[m] || p->rows[meant[m] - 1] == SIZE_MAX) continue;
            XrXirStatus status = binding_lens_room(w, (void **)&w->sites, w->site_count, &w->site_capacity, sizeof(*w->sites));
            if (status != XR_XIR_OK) return status;
            w->sites[w->site_count++] = (BindingLensSite){p->rows[meant[m] - 1], p->documents[range.module], range.line, range.column};
        }
    }
    return binding_lens_poll(w);
}
static int binding_lens_site_order(const void *left, const void *right) {
    const BindingLensSite *a = left, *b = right;
    if (a->row != b->row) return a->row < b->row ? -1 : 1;
    if (a->document != b->document) return a->document < b->document ? -1 : 1;
    if (a->line != b->line) return a->line < b->line ? -1 : 1;
    return (a->column > b->column) - (a->column < b->column);
}
static int binding_lens_row_order(const void *left, const void *right) {
    const BindingLensRow *a = left, *b = right;
    if (a->range.start.line != b->range.start.line) return a->range.start.line < b->range.start.line ? -1 : 1;
    return (a->range.start.character > b->range.start.character) - (a->range.start.character < b->range.start.character);
}
static XrXirStatus binding_lens_collect(BindingLenses *w, const XlspSourceDocument *text) {
    XrXirStatus status = XR_XIR_OK;
    for (size_t root = 0; root < w->corpus->program_count && status == XR_XIR_OK; ++root) {
        BindingLensProgram program = {0};
        status = binding_lens_open(w, text, root, &program);
        if (status == XR_XIR_OK) status = binding_lens_sites(w, &program);
        xr_compile_resources_free(program.rows);
        xr_compile_resources_free(program.documents);
    }
    if (status != XR_XIR_OK) return status;
    if (w->site_count) qsort(w->sites, w->site_count, sizeof(*w->sites), binding_lens_site_order);
    for (size_t i = 0; i < w->site_count; ++i)
        if (!i || binding_lens_site_order(&w->sites[i - 1], &w->sites[i])) ++w->rows[w->sites[i].row].references;
    if (w->row_count) qsort(w->rows, w->row_count, sizeof(*w->rows), binding_lens_row_order);
    return XR_XIR_OK;
}
static bool binding_lens_member(XrJsonValue *object,const char *key,XrJsonValue *value) {
    if(!value)return false;
    int before=object->as.object.count;
    xjson_object_set_new(object,key,value);
    if(object->as.object.count==before){xjson_free(value);return false;}if(object->as.object.count!=before+1)return false;
    XrJsonMember *m=&object->as.object.members[before];return m->key&&m->value==value&&m->key_len==strlen(key)&&!memcmp(m->key,key,m->key_len);
}
static XrJsonValue *binding_lens_integer(uint32_t number){XrJsonValue *v=xjson_new_number(0);if(v){v->is_integer=true;v->as.integer=number;}return v;}
static XrJsonValue *binding_lens_position(XrLspPosition p) {
    XrJsonValue *v=xjson_new_object();if(v&&(!binding_lens_member(v,"line",binding_lens_integer(p.line))||!binding_lens_member(v,"character",binding_lens_integer(p.character)))){xjson_free(v);v=NULL;}return v;
}
static XrJsonValue *binding_lens_json(BindingLensRow row) {
    char title[64];int n=snprintf(title,sizeof(title),"%u reference%s",row.references,row.references==1?"":"s");if(n<=0||(size_t)n>=sizeof(title))return NULL;
    XrJsonValue *lens=xjson_new_object(),*range=xjson_new_object(),*command=xjson_new_object();if(!lens||!range||!command)goto failed;
    if(!binding_lens_member(range,"start",binding_lens_position(row.range.start))||!binding_lens_member(range,"end",binding_lens_position(row.range.end)))goto failed;
    if(!binding_lens_member(command,"title",xjson_new_string(title))||!binding_lens_member(command,"command",xjson_new_string("")))goto failed;
    {XrJsonValue *moved=range;range=NULL;if(!binding_lens_member(lens,"range",moved))goto failed;}
    {XrJsonValue *moved=command;command=NULL;if(!binding_lens_member(lens,"command",moved))goto failed;}return lens;
failed:
    xjson_free(range);xjson_free(command);xjson_free(lens);return NULL;
}
XR_FUNC XrXirStatus xlsp_source_binding_lenses_json(XrCompileResources *resources, const XlspSourceCorpus *corpus,
    const XlspSourceBindings *bindings, XrJsonValue **out, XrCompileRequestControl *control) {
    if (!resources || !corpus || !bindings || !out || *out) return XR_XIR_BAD_STRUCTURE;
    BindingLenses w = {.resources = resources, .corpus = corpus, .bindings = bindings, .control = control};
    XrJsonValue *result = xjson_new_array();
    XrXirStatus status = result ? binding_lens_collect(&w, &corpus->documents[corpus->entry]) : XR_XIR_OUT_OF_MEMORY;
    for (size_t i = 0; i < w.row_count && status == XR_XIR_OK; ++i) {
        XrJsonValue *lens = binding_lens_json(w.rows[i]);
        int before = result->as.array.count;
        if (lens) xjson_array_push(result, lens);
        if (result->as.array.count == before) {
            xjson_free(lens);
            status = XR_XIR_OUT_OF_MEMORY;
        }
    }
    if (status == XR_XIR_OK) status = binding_lens_poll(&w);
    if (status == XR_XIR_OK) {
        *out = result;
        result = NULL;
    }
    xjson_free(result);
    xr_compile_resources_free(w.rows);
    xr_compile_resources_free(w.sites);
    return status;
}
