/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_workspace_symbols.c - Matches of the file index and of the open texts
 */
#include "xlsp_workspace_symbols.h"
#include "xlsp_index_json.h"
#include "xlsp_server.h"
#include "../../types/xcompile_memory.h"
#include <string.h>

/* The client asks again with a longer text, so a short list is enough. */
enum { WORKSPACE_SYMBOL_LIMIT = 100 };
typedef struct WorkspaceSymbol {
    char *uri, *name;
    XrLspRange selection;
    XrLspSymbolKind kind;
} WorkspaceSymbol;
struct XlspWorkspaceSymbols {
    XrCompileResources *resources;
    char *text;
    size_t length;
    size_t count;
    WorkspaceSymbol items[WORKSPACE_SYMBOL_LIMIT];
};
typedef struct SymbolCapture {
    XlspWorkspaceSymbols *symbols;
    const XrLspDocTable *open;
} SymbolCapture;

static XrXirStatus symbols_copy(XrCompileResources *resources, const char *text, size_t length, char **output) {
    XrXirStatus status = xir_compile_resource_status(xr_compile_resources_alloc(resources, length + 1, (void **)output));
    if (status != XR_XIR_OK) return status;
    if (length) memcpy(*output, text, length);
    (*output)[length] = '\0';
    return XR_XIR_OK;
}
static bool symbols_match(const XlspWorkspaceSymbols *symbols, const char *name) {
    bool found = false;
    return index_json_contains(name, symbols->text, symbols->length, &found) == XR_XIR_OK && found;
}
/* The index names a file in one spelling; the client may use another one. */
static bool symbols_open(const XrLspDocTable *table, const char *file_uri) {
    for (int i = 0; i < table->bucket_count; ++i)
        for (const XrLspDocBucket *bucket = table->buckets[i]; bucket; bucket = bucket->next)
            if (!strcmp(bucket->doc->file_uri, file_uri)) return true;
    return false;
}
static XrXirStatus symbols_take(const XlspIndexedSymbol *view, void *context) {
    SymbolCapture *capture = context;
    XlspWorkspaceSymbols *symbols = capture->symbols;
    if (symbols->count == WORKSPACE_SYMBOL_LIMIT || !symbols_match(symbols, view->symbol->name) ||
        symbols_open(capture->open, view->uri)) return XR_XIR_OK;
    WorkspaceSymbol *symbol = &symbols->items[symbols->count++];
    symbol->kind = view->symbol->kind;
    symbol->selection = view->symbol->selection;
    XrXirStatus status = symbols_copy(symbols->resources, view->uri, strlen(view->uri), &symbol->uri);
    if (status == XR_XIR_OK)
        status = symbols_copy(symbols->resources, view->symbol->name, strlen(view->symbol->name), &symbol->name);
    return status;
}
XR_FUNC void xlsp_workspace_symbols_free(XlspWorkspaceSymbols *symbols) {
    if (!symbols) return;
    for (size_t i = 0; i < symbols->count; ++i) {
        xr_compile_resources_free(symbols->items[i].uri);
        xr_compile_resources_free(symbols->items[i].name);
    }
    xr_compile_resources_free(symbols->text);
    xr_compile_resources_free(symbols);
}
XR_FUNC XrXirStatus xlsp_workspace_symbols_capture(XrCompileResources *resources, const XlspSourceIndexStore *store,
    const XrLspDocTable *open, const char *text, size_t length, XlspWorkspaceSymbols **output) {
    if (!resources || !store || !open || !text || length == SIZE_MAX || !output || *output) return XR_XIR_BAD_STRUCTURE;
    XlspWorkspaceSymbols *symbols = NULL;
    XrXirStatus status = xir_compile_resource_status(
        xr_compile_resources_calloc(resources, 1, sizeof(*symbols), (void **)&symbols));
    if (status != XR_XIR_OK) return status;
    symbols->resources = resources;
    symbols->length = length;
    status = symbols_copy(resources, text, length, &symbols->text);
    SymbolCapture capture = {symbols, open};
    if (status == XR_XIR_OK) status = xlsp_source_index_store_visit(store, symbols_take, &capture);
    if (status == XR_XIR_OK) *output = symbols;
    else xlsp_workspace_symbols_free(symbols);
    return status;
}
static XrXirStatus symbols_add(XrJsonValue *array, const char *uri, const char *name, XrLspSymbolKind kind,
    XrLspRange selection) {
    XrJsonValue *symbol = xjson_new_object(), *location = xjson_new_object();
    bool built = symbol && location && index_json_member(location, "uri", xjson_new_string(uri)) &&
        index_json_member(location, "range", index_json_range(selection));
    if (!built) {
        xjson_free(location);
        location = NULL;
    }
    built = built && index_json_member(symbol, "location", location) &&
        index_json_member(symbol, "name", xjson_new_string(name)) &&
        index_json_member(symbol, "kind", xjson_new_number(kind));
    int count = array->as.array.count;
    if (built) xjson_array_push(array, symbol);
    if (array->as.array.count == count + 1) return XR_XIR_OK;
    xjson_free(symbol);
    return XR_XIR_OUT_OF_MEMORY;
}
/* A text with syntax mistakes still has the names that could be read. */
static XrXirStatus symbols_add_text(const XlspWorkspaceSymbols *symbols, const XlspSourceDocument *document,
    XrJsonValue *array) {
    XlspSourceIndex *index = NULL;
    XrXirStatus status = xlsp_source_index_build(symbols->resources, document, &index);
    size_t count = 0;
    const XlspSourceIndexSymbol *items = status == XR_XIR_OK ? xlsp_source_index_symbols(index, &count) : NULL;
    for (size_t i = 0; i < count && status == XR_XIR_OK && array->as.array.count < WORKSPACE_SYMBOL_LIMIT; ++i)
        if (symbols_match(symbols, items[i].name))
            status = symbols_add(array, document->uri, items[i].name, items[i].kind, items[i].selection);
    xlsp_source_index_free(index);
    return status;
}
XR_FUNC XrXirStatus xlsp_workspace_symbols_json(const XlspWorkspaceSymbols *symbols, const XlspOpenTexts *texts,
    XrCompileRequestControl *control, XrJsonValue **output) {
    if (!symbols || !output || *output) return XR_XIR_BAD_STRUCTURE;
    XrJsonValue *array = xjson_new_array();
    XrXirStatus status = array ? XR_XIR_OK : XR_XIR_OUT_OF_MEMORY;
    size_t count = 0;
    const XlspSourceDocument *documents = xlsp_open_texts_items(texts, &count);
    for (size_t i = 0; i < count && status == XR_XIR_OK; ++i) {
        if (control) status = xir_compile_resource_status(xr_compile_request_control_poll(control));
        if (status == XR_XIR_OK) status = symbols_add_text(symbols, &documents[i], array);
    }
    for (size_t i = 0; i < symbols->count && status == XR_XIR_OK && array->as.array.count < WORKSPACE_SYMBOL_LIMIT; ++i) {
        const WorkspaceSymbol *symbol = &symbols->items[i];
        status = symbols_add(array, symbol->uri, symbol->name, symbol->kind, symbol->selection);
    }
    if (status == XR_XIR_OK) *output = array;
    else xjson_free(array);
    return status;
}
