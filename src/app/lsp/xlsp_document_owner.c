/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_document_owner.c - Texts of the open documents, changed only as a whole
 */
#include "xlsp_server.h"
#include "../../api/xsource_compile.h"
#include "../../base/xchecks.h"
#include "../../base/xmalloc.h"
#include "../../types/xcompile_memory.h"
#include <string.h>

XR_FUNC void xlsp_document_destroy(XrLspDocument *doc) {
    if (!doc) return;
    xlsp_source_buffer_free(doc->buffer);
    xlsp_source_tokens_free(doc->source_tokens);
    xr_free(doc->file_uri);
    xr_free(doc->uri);
    xr_free(doc);
}
XR_FUNC XlspSourceDocument xlsp_document_source(const XrLspDocument *doc) {
    return (XlspSourceDocument){doc->uri, xlsp_source_buffer_text(doc->buffer), strlen(doc->uri),
        xlsp_source_buffer_length(doc->buffer), xlsp_source_buffer_version(doc->buffer)};
}
XR_FUNC XrLspDocument *xlsp_document_get(const XrLspServer *server, const char *uri) {
    return xlsp_document_store_get(server->doc_table, uri);
}
static XrXirStatus document_resources(XrCompileResources **resources) {
    XrCompileResourceLimits limits = xr_source_compile_default_resource_limits();
    return xir_compile_resource_status(xr_compile_resources_new(&limits, resources));
}
/* Only a file can be compiled, so nothing else becomes a document. */
static XrXirStatus document_build(XrCompileResources *resources, const XlspSourceDocument *input, XrLspDocument *doc) {
    char *path = NULL, *canonical = NULL;
    XrXirStatus status = xlsp_source_uri_path(resources, input->uri, input->uri_length, &path);
    if (status == XR_XIR_OK) status = xlsp_index_file_uri(resources, path, &canonical);
    if (status == XR_XIR_OK)
        status = xlsp_source_buffer_new(resources, input->text, input->length, (int)input->version, &doc->buffer);
    if (status == XR_XIR_OK) {
        doc->uri = xr_strndup(input->uri, input->uri_length);
        doc->file_uri = xr_strdup(canonical);
        if (!doc->uri || !doc->file_uri) status = XR_XIR_OUT_OF_MEMORY;
    }
    xr_compile_resources_free(canonical);
    xr_compile_resources_free(path);
    return status;
}
XR_FUNC XrXirStatus xlsp_document_open(XrLspServer *server, const XlspSourceDocument *input) {
    XR_DCHECK(server && input && input->uri && input->text, "an open document has a name and a text");
    XrCompileResources *resources = NULL;
    XlspDocumentInsertion insertion = {0};
    XrLspDocument *doc = xr_calloc(1, sizeof(*doc));
    XrXirStatus status = doc ? document_resources(&resources) : XR_XIR_OUT_OF_MEMORY;
    if (status == XR_XIR_OK) status = document_build(resources, input, doc);
    /* A second `didOpen` without `didClose` is a mistake of the client. */
    if (status == XR_XIR_OK && xlsp_document_get(server, doc->uri)) status = XR_XIR_BAD_STAGE;
    if (status == XR_XIR_OK && !(xlsp_document_store_prepare(server->doc_table, doc->uri, doc, &insertion) &&
            xlsp_document_store_commit(&insertion))) status = XR_XIR_OUT_OF_MEMORY;
    xlsp_document_store_abort(&insertion);
    xr_compile_resources_release(resources);
    if (status != XR_XIR_OK) {
        xlsp_document_destroy(doc);
        return status;
    }
    doc->server = server;
    xlsp_server_sources_changed(server, XLSP_CHECK_NOW);
    return XR_XIR_OK;
}
XR_FUNC XrXirStatus xlsp_document_apply_changes(XrLspDocument *doc, const XrJsonValue *changes, int version) {
    XrCompileResources *resources = NULL;
    XlspSourceBuffer *buffer = NULL;
    XrXirStatus status = document_resources(&resources);
    if (status == XR_XIR_OK)
        status = xlsp_source_buffer_edit_json(resources, xlsp_source_buffer_text(doc->buffer),
            xlsp_source_buffer_length(doc->buffer), xlsp_source_buffer_version(doc->buffer), changes, version, &buffer);
    xr_compile_resources_release(resources);
    if (status != XR_XIR_OK) return status;
    xlsp_source_buffer_free(doc->buffer);
    doc->buffer = buffer;
    xlsp_server_sources_changed(doc->server, XLSP_CHECK_AFTER_TYPING);
    return XR_XIR_OK;
}
XR_FUNC bool xlsp_document_close(XrLspServer *server, const char *uri) {
    if (!xlsp_document_get(server, uri)) return false;
    xlsp_document_store_remove(server->doc_table, uri);
    server->views_old = true; // The file counts again, which can have another text
    xlsp_server_sources_changed(server, XLSP_CHECK_NOW);
    return true;
}
