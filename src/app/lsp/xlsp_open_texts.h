/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_open_texts.h - Copies of the open documents for work on another thread
 */
#ifndef XLSP_OPEN_TEXTS_H
#define XLSP_OPEN_TEXTS_H
#include "xlsp_document_store.h"
#include "xlsp_source_query.h"

/* Owns every URI and text and keeps the ledger alive that paid for them. */
typedef struct XlspOpenTexts XlspOpenTexts;
XR_FUNC XrXirStatus xlsp_open_texts_copy(XrCompileResources *,const XlspSourceDocument *,size_t,XlspOpenTexts **);
/* All documents of the table. Only the event thread may call this. */
XR_FUNC XrXirStatus xlsp_open_texts_capture(XrCompileResources *,const XrLspDocTable *,XlspOpenTexts **);
XR_FUNC const XlspSourceDocument *xlsp_open_texts_items(const XlspOpenTexts *,size_t *count);
/* False when the URI names none of them. */
XR_FUNC bool xlsp_open_texts_find(const XlspOpenTexts *,const char *uri,size_t length,size_t *index);
XR_FUNC void xlsp_open_texts_free(XlspOpenTexts *);
#endif // XLSP_OPEN_TEXTS_H
