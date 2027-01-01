/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_inlay.inc.c - Inlay hints from the facts of a program
 */
#include "xlsp_index_json.h"
#include "xlsp_source_inlay.h"

/* The numbers of the protocol. */
typedef enum InlayKind { INLAY_TYPE = 1, INLAY_PARAMETER = 2 } InlayKind;
typedef struct InlayFile {
    SemanticFile file;
    XrLspRange range;
    XrJsonValue *items;
} InlayFile;

static bool inlay_before(XrLspPosition a, XrLspPosition b) {
    return a.line < b.line || (a.line == b.line && a.character < b.character);
}
/* True for a place in the lines that the editor shows. */
static bool inlay_position(const InlayFile *inlay, uint32_t module, int line, int column, XrLspPosition *output) {
    const LspSourceText *text = inlay->file.text;
    return module == text->module && line > 0 && lsp_position(text, false, output, &line, &column) == XR_XIR_OK &&
        !inlay_before(*output, inlay->range.start) && !inlay_before(inlay->range.end, *output);
}
/* Takes over the label. A type that cannot be told has no hint. */
static XrXirStatus inlay_add(InlayFile *inlay, XrLspPosition position, InlayKind kind, LspHoverBuilder *label) {
    XrXirStatus status = label->status;
    if (status == XR_XIR_OK) {
        XrJsonValue *item = xjson_new_object();
        const bool built = item && index_json_member(item, "position", index_json_position(position)) &&
            index_json_member(item, "label", xjson_new_string(label->text)) &&
            index_json_member(item, "kind", xjson_new_number(kind)) &&
            (kind == INLAY_TYPE || index_json_member(item, "paddingRight", xjson_new_bool(true)));
        if (!built || !xjson_array_push(inlay->items, item)) {
            xjson_free(item);
            status = XR_XIR_OUT_OF_MEMORY;
        }
    }
    xr_compile_resources_free(label->text);
    return status == XR_XIR_UNRESOLVED || status == XR_XIR_UNSUPPORTED ? XR_XIR_OK : status;
}
static XrXirStatus inlay_types(InlayFile *inlay) {
    XrXirStatus status = XR_XIR_OK;
    for (uint32_t i = 0; i < inlay->file.view->declaration_count && status == XR_XIR_OK; ++i) {
        const XrXirSourceDeclarationSyntax *fact = &inlay->file.syntax->declarations[i];
        XrLspPosition position = {0};
        if (!(fact->flags & XR_XIR_SOURCE_SYNTAX_UNTOLD_TYPE) ||
            !inlay_position(inlay, fact->name.module, fact->name.end_line, fact->name.end_column, &position)) continue;
        LspHoverBuilder label = {.snapshot = inlay->file.snapshot};
        hover_text(&label, ": ");
        hover_type(&label, inlay->file.view, inlay->file.view->declarations[i].type);
        status = inlay_add(inlay, position, INLAY_TYPE, &label);
    }
    return status;
}
static XrXirStatus inlay_arguments(InlayFile *inlay, const XrXirSourceCall *call) {
    XrXirStatus status = XR_XIR_OK;
    /* The only argument of a call needs no explanation beside the name of what is called. */
    if (!call->argument_binding_known || call->argument_count < 2) return status;
    for (uint32_t a = 0; a < call->argument_count && status == XR_XIR_OK; ++a) {
        const XrXirSourceArgument *argument = &call->arguments[a];
        XrLspPosition position = {0};
        if (!argument->parameter || !inlay_position(inlay, call->range.module, argument->line, argument->column, &position)) continue;
        LspHoverBuilder label = {.snapshot = inlay->file.snapshot};
        hover_text(&label, argument->parameter);
        hover_text(&label, ":");
        status = inlay_add(inlay, position, INLAY_PARAMETER, &label);
    }
    return status;
}
static XrXirStatus inlay_parameters(InlayFile *inlay) {
    const XrXirSourceCalls *calls = xr_xir_tree_facts_calls(inlay->file.snapshot->query);
    XrXirStatus status = calls ? XR_XIR_OK : XR_XIR_BAD_STRUCTURE;
    for (uint32_t i = 0; status == XR_XIR_OK && i < calls->count; ++i) status = inlay_arguments(inlay, &calls->items[i]);
    return status;
}
XR_FUNC XrXirStatus xlsp_source_inlay_json(const XlspSourceSnapshot *s, const XlspSourceInlayRequest *request,
    XrJsonValue **output) {
    const XrXirTreeFactsView *view = xr_xir_tree_facts_view(s->query);
    InlayFile inlay = {.file = {.snapshot = s, .text = semantic_text(s, request->uri, request->uri_length), .view = view,
        .syntax = lsp_syntax(s, view)}, .range = request->range};
    if (!inlay.file.text || !inlay.file.syntax) return XR_XIR_UNRESOLVED;
    inlay.items = xjson_new_array();
    XrXirStatus status = inlay.items ? XR_XIR_OK : XR_XIR_OUT_OF_MEMORY;
    if (status == XR_XIR_OK && request->types) status = inlay_types(&inlay);
    if (status == XR_XIR_OK && request->parameters) status = inlay_parameters(&inlay);
    if (status == XR_XIR_OK) *output = inlay.items;
    else xjson_free(inlay.items);
    return status;
}
