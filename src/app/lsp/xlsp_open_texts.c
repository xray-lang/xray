/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_open_texts.c - One allocation for each copied document
 */
#include "xlsp_open_texts.h"
#include "xlsp_server.h"
#include "../../base/xchecks.h"
#include "../../types/xcompile_memory.h"
#include <string.h>

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4200) /* C11 flexible array member */
#endif
struct XlspOpenTexts {
    XrCompileResources *resources;
    size_t count;
    XlspSourceDocument items[]; // Each URI begins an allocation that holds the text as well
};
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

static XrXirStatus texts_new(XrCompileResources *resources, size_t count, XlspOpenTexts **output) {
    if (!resources || !output || *output) return XR_XIR_BAD_STRUCTURE;
    if (count > (SIZE_MAX - sizeof(XlspOpenTexts)) / sizeof(XlspSourceDocument)) return XR_XIR_OVERFLOW;
    XlspOpenTexts *texts = NULL;
    XrXirStatus status = xir_compile_resource_status(xr_compile_resources_calloc(resources, 1,
        sizeof(*texts) + count * sizeof(texts->items[0]), (void **)&texts));
    if (status != XR_XIR_OK) return status;
    texts->resources = resources;
    *output = texts;
    return XR_XIR_OK;
}
static XrXirStatus texts_add(XlspOpenTexts *texts, const XlspSourceDocument *input) {
    if (!input->uri || (!input->text && input->length) || input->version < INT32_MIN || input->version > INT32_MAX)
        return XR_XIR_BAD_STRUCTURE;
    if (input->uri_length > SIZE_MAX - 2 || input->length > SIZE_MAX - 2 - input->uri_length) return XR_XIR_OVERFLOW;
    char *bytes = NULL;
    XrXirStatus status = xir_compile_resource_status(xr_compile_resources_alloc(texts->resources,
        input->uri_length + input->length + 2, (void **)&bytes));
    if (status != XR_XIR_OK) return status;
    char *text = bytes + input->uri_length + 1;
    memcpy(bytes, input->uri, input->uri_length);
    bytes[input->uri_length] = '\0';
    if (input->length) memcpy(text, input->text, input->length);
    text[input->length] = '\0';
    texts->items[texts->count++] = (XlspSourceDocument){bytes, text, input->uri_length, input->length, input->version};
    return XR_XIR_OK;
}
XR_FUNC void xlsp_open_texts_free(XlspOpenTexts *texts) {
    if (!texts) return;
    for (size_t i = 0; i < texts->count; ++i) xr_compile_resources_free((char *)texts->items[i].uri);
    xr_compile_resources_free(texts);
}
XR_FUNC XrXirStatus xlsp_open_texts_copy(XrCompileResources *resources, const XlspSourceDocument *documents,
    size_t count, XlspOpenTexts **output) {
    XlspOpenTexts *texts = NULL;
    if (!output || *output) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status = texts_new(resources, count, &texts);
    for (size_t i = 0; i < count && status == XR_XIR_OK; ++i) status = texts_add(texts, &documents[i]);
    if (status == XR_XIR_OK) *output = texts;
    else xlsp_open_texts_free(texts);
    return status;
}
XR_FUNC XrXirStatus xlsp_open_texts_capture(XrCompileResources *resources, const XrLspDocTable *table,
    XlspOpenTexts **output) {
    XR_DCHECK(table && output && !*output, "a capture needs the live table and an empty receiver");
    XlspOpenTexts *texts = NULL;
    XrXirStatus status = texts_new(resources, (size_t)table->doc_count, &texts);
    for (int i = 0; i < table->bucket_count && status == XR_XIR_OK; ++i) {
        for (const XrLspDocBucket *bucket = table->buckets[i]; bucket && status == XR_XIR_OK; bucket = bucket->next) {
            XlspSourceDocument document = xlsp_document_source(bucket->doc);
            status = texts_add(texts, &document);
        }
    }
    if (status == XR_XIR_OK) *output = texts;
    else xlsp_open_texts_free(texts);
    return status;
}
XR_FUNC const XlspSourceDocument *xlsp_open_texts_items(const XlspOpenTexts *texts, size_t *count) {
    *count = texts ? texts->count : 0;
    return texts ? texts->items : NULL;
}
XR_FUNC bool xlsp_open_texts_find(const XlspOpenTexts *texts, const char *uri, size_t length, size_t *index) {
    for (size_t i = 0; texts && i < texts->count; ++i) {
        if (texts->items[i].uri_length != length || memcmp(texts->items[i].uri, uri, length)) continue;
        *index = i;
        return true;
    }
    return false;
}
