/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_references.c - Sort the places of a name by file
 */
#include "xlsp_source_references.h"
#include "xlsp_index_json.h"
#include "xlsp_source_file.h"
#include "xlsp_source_snapshot_internal.h"
#include "../../types/xcompile_memory.h"
#include <stdlib.h>

/* Documents come first in the numbers of the files, and then those read here. */
typedef struct ReferenceFile {
    const char *path; // Of a module, which has the same one in every program
    XlspSourceFile file;
} ReferenceFile;
typedef struct ReferenceRow {
    size_t file;
    XrXirSourceRange range;
    bool declares;
} ReferenceRow;
typedef struct References {
    XrCompileResources *resources;
    const XlspSourceBindings *bindings;
    size_t document_count;
    ReferenceFile *files;
    size_t file_count, file_capacity;
    ReferenceRow *rows;
    size_t row_count, row_capacity;
} References;

static XrXirStatus references_room(References *w, void **items, size_t count, size_t *capacity, size_t size) {
    if (count < *capacity) return XR_XIR_OK;
    const size_t next = *capacity ? *capacity * 2 : 32;
    if (next > SIZE_MAX / size) return XR_XIR_BUDGET;
    XrXirStatus status = xir_compile_resource_status(xr_compile_resources_resize(w->resources, items, next * size));
    if (status == XR_XIR_OK) *capacity = next;
    return status;
}
/* The number of a file that is no document, read at its first place. */
static XrXirStatus references_file(References *w, const XrXirSourceQueryModule *module, size_t *output) {
    for (size_t i = 0; i < w->file_count; ++i) {
        if (!xlsp_source_path_equal(w->files[i].path, module->path)) continue;
        *output = w->document_count + i;
        return XR_XIR_OK;
    }
    XrXirStatus status = references_room(w, (void **)&w->files, w->file_count, &w->file_capacity, sizeof(*w->files));
    if (status != XR_XIR_OK) return status;
    ReferenceFile file = {.path = module->path};
    status = xlsp_source_file_read(w->resources, module, &file.file);
    if (status != XR_XIR_OK && !xlsp_source_file_unusable(status)) return status;
    *output = w->document_count + w->file_count;
    w->files[w->file_count++] = file;
    return XR_XIR_OK;
}
static XrXirStatus references_add(void *owner, const XlspSourcePlace *place) {
    References *w = owner;
    const size_t program = place->means.program;
    size_t file = xlsp_source_bindings_document(w->bindings, program, place->range.module);
    XrXirStatus status = XR_XIR_OK;
    if (file == SIZE_MAX) {
        const XrXirSourceQueryModule *module = &xlsp_source_bindings_view(w->bindings, program)->modules[place->range.module];
        if (!module->path || !*module->path) return XR_XIR_OK;
        status = references_file(w, module, &file);
    }
    if (status == XR_XIR_OK) status = references_room(w, (void **)&w->rows, w->row_count, &w->row_capacity, sizeof(*w->rows));
    if (status == XR_XIR_OK) w->rows[w->row_count++] = (ReferenceRow){file, place->range, place->declares};
    return status;
}
/* A place of a declaration comes before the same place of a reference. */
static int references_order(const void *left, const void *right) {
    const ReferenceRow *a = left, *b = right;
    if (a->file != b->file) return a->file < b->file ? -1 : 1;
    if (a->range.line != b->range.line) return a->range.line < b->range.line ? -1 : 1;
    if (a->range.column != b->range.column) return a->range.column < b->range.column ? -1 : 1;
    return (int)b->declares - (int)a->declares;
}
static bool references_again(const References *w, size_t i) {
    const ReferenceRow *a = &w->rows[i - 1], *b = &w->rows[i];
    return a->file == b->file && a->range.line == b->range.line && a->range.column == b->range.column;
}
static void references_free(References *w) {
    for (size_t i = 0; i < w->file_count; ++i) xlsp_source_file_free(&w->files[i].file);
    xr_compile_resources_free(w->files);
    xr_compile_resources_free(w->rows);
}
static XrXirStatus references_push(const References *w, const XlspSourceCorpus *corpus, const ReferenceRow *row,
    XrJsonValue *list) {
    const XlspSourceFile *file = row->file < w->document_count ? NULL : &w->files[row->file - w->document_count].file;
    if (file && !file->lines) return XR_XIR_OK;
    XrLspRange range = {0};
    XrXirStatus status = XR_XIR_OK;
    if (!file) status = xlsp_source_bindings_range(w->bindings, row->file, row->range, &range);
    else {
        status = xlsp_source_lines_position(file->lines, row->range.line, row->range.column, &range.start);
        if (status == XR_XIR_OK)
            status = xlsp_source_lines_position(file->lines, row->range.end_line, row->range.end_column, &range.end);
    }
    if (status != XR_XIR_OK) return status;
    const XlspSourceDocument *document = file ? NULL : &corpus->documents[row->file];
    XrJsonValue *uri = file ? xjson_new_string(file->uri) : xjson_new_string_n(document->uri, document->uri_length);
    XrJsonValue *item = xjson_new_object();
    if (!item) {
        xjson_free(uri);
        return XR_XIR_OUT_OF_MEMORY;
    }
    const int count = list->as.array.count;
    if (index_json_member(item, "uri", uri) && index_json_member(item, "range", index_json_range(range)))
        xjson_array_push(list, item);
    if (list->as.array.count == count + 1) return XR_XIR_OK;
    xjson_free(item);
    return XR_XIR_OUT_OF_MEMORY;
}
XR_FUNC XrXirStatus xlsp_source_references_json(XrCompileResources *resources, const XlspSourceCorpus *corpus,
    const XlspSourceBindings *bindings, const XlspSourceNames *names, size_t name, bool include_declaration,
    XrJsonValue **output) {
    References w = {.resources = resources, .bindings = bindings, .document_count = corpus->count};
    XrJsonValue *list = xjson_new_array();
    XrXirStatus status = list ? xlsp_source_names_places(names, name, true, references_add, &w) : XR_XIR_OUT_OF_MEMORY;
    if (status == XR_XIR_OK && w.row_count) qsort(w.rows, w.row_count, sizeof(*w.rows), references_order);
    for (size_t i = 0; i < w.row_count && status == XR_XIR_OK; ++i) {
        if ((i && references_again(&w, i)) || (w.rows[i].declares && !include_declaration)) continue;
        status = references_push(&w, corpus, &w.rows[i], list);
    }
    references_free(&w);
    if (status == XR_XIR_OK) *output = list;
    else xjson_free(list);
    return status;
}
