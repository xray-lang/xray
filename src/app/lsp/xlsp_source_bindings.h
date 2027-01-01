/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_bindings.h - Canonical Source binding observation owner
 *
 * KEY CONCEPT:
 *   Canonical Source owns binding semantics. Consumers retain exact owned facts
 *   and reject unavailable evidence without publishing partial edits.
 */
#ifndef XLSP_SOURCE_BINDINGS_H
#define XLSP_SOURCE_BINDINGS_H
#include "xlsp_source_query.h"
#include "../../xir/xxir_source_calls.h"
#include "../../xir/xxir_source_type_facts.h"
#include "../../base/xcompile_request.h"
typedef struct XlspSourceBindings XlspSourceBindings;
/* The programs of a corpus, with what an editor asks about beyond the plain
 * navigation: direct bindings, calls and types. A program with mistakes is
 * there too, and its type facts say which names have no certain meaning. Every
 * document replaces its file. The corpus and the control are only borrowed
 * during the call; the texts must stay as long as the lines of a document are
 * used. */
XR_FUNC XrXirStatus xlsp_source_bindings_build(const XrXirCompileContext *,const XlspSourceCorpus *,XlspSourceBindings **,
    XrCompileRequestControl *);
XR_FUNC void xlsp_source_bindings_free(XlspSourceBindings *);
/* The next four count programs, the others documents. */
XR_FUNC size_t xlsp_source_bindings_count(const XlspSourceBindings *);
XR_FUNC const XrXirSourceView *xlsp_source_bindings_view(const XlspSourceBindings *,size_t);
XR_FUNC const XrXirSourceSyntaxView *xlsp_source_bindings_syntax(const XlspSourceBindings *,size_t);
XR_FUNC const XrXirSourceCalls *xlsp_source_bindings_calls(const XlspSourceBindings *,size_t);
XR_FUNC const XrXirSourceTypeFacts *xlsp_source_bindings_types(const XlspSourceBindings *,size_t);
XR_FUNC const char *xlsp_source_bindings_path(const XlspSourceBindings *,size_t);
/* The document that a module of a program is read from; SIZE_MAX without one. */
XR_FUNC size_t xlsp_source_bindings_document(const XlspSourceBindings *,size_t program,uint32_t module);
/* A range of the program in one document as the protocol counts it, and the
 * offset of its start. The text of the documents must still exist. */
XR_FUNC XrXirStatus xlsp_source_bindings_range(const XlspSourceBindings *,size_t,XrXirSourceRange,XrLspRange *);
XR_FUNC XrXirStatus xlsp_source_bindings_offset(const XlspSourceBindings *,size_t,XrXirSourceRange,size_t *);
/* The place of a client; the end of a name belongs to the name. */
XR_FUNC XrXirStatus xlsp_source_bindings_cursor(const XlspSourceBindings *,size_t,XrLspPosition,XlspSourceCursor *);
#endif // XLSP_SOURCE_BINDINGS_H
