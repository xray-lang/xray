/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_offers.inc.c - Completion items from the facts of a program
 */
#include "xlsp_index_json.h"
#include "xlsp_source_offers.h"
#include "../../xir/xxir_source_offers.h"

XR_FUNC bool xlsp_source_item_json(XrJsonValue *items, const XlspSourceItem *item) {
    const char order[] = {(char)item->order, '\0'};
    XrJsonValue *value = xjson_new_object();
    if (!value) return false;
    const bool built = index_json_member(value, "label", xjson_new_string(item->label)) &&
        index_json_member(value, "kind", xjson_new_number(item->kind)) &&
        index_json_member(value, "sortText", xjson_new_string(order)) &&
        (!item->detail || index_json_member(value, "detail", xjson_new_string(item->detail)));
    if (built && xjson_array_push(items, value)) return true;
    xjson_free(value);
    return false;
}
static XrLspCompletionKind offer_kind(const SemanticFile *file, const XrXirSourceDeclaration *d) {
    switch (semantic_kind(file, d).type) {
    case XLSP_TOKEN_METHOD: return XR_COMPLETION_METHOD;
    case XLSP_TOKEN_FUNCTION: return XR_COMPLETION_FUNCTION;
    case XLSP_TOKEN_VARIABLE: return d->mutable ? XR_COMPLETION_VARIABLE : XR_COMPLETION_CONSTANT;
    case XLSP_TOKEN_PROPERTY: return d->signature ? XR_COMPLETION_PROPERTY : XR_COMPLETION_FIELD;
    case XLSP_TOKEN_CLASS: return XR_COMPLETION_CLASS;
    case XLSP_TOKEN_ENUM: return XR_COMPLETION_ENUM;
    case XLSP_TOKEN_ENUM_MEMBER: return XR_COMPLETION_ENUM_MEMBER;
    case XLSP_TOKEN_INTERFACE: return XR_COMPLETION_INTERFACE;
    case XLSP_TOKEN_TYPE_PARAMETER: return XR_COMPLETION_TYPE_PARAMETER;
    case XLSP_TOKEN_NAMESPACE: return XR_COMPLETION_MODULE;
    case XLSP_TOKEN_TYPE: case XLSP_TOKEN_STRUCT: return XR_COMPLETION_STRUCT;
    default: return XR_COMPLETION_VARIABLE;
    }
}
static XlspSourceItemOrder offer_order(const XrXirSourceOffer *offer, const XrXirSourceDeclaration *d) {
    switch (offer->place) {
    case XR_XIR_SOURCE_OFFER_MODULE: return d->kind == XR_XIR_SOURCE_IMPORT ? XLSP_ITEM_IMPORT : XLSP_ITEM_MODULE;
    case XR_XIR_SOURCE_OFFER_LANGUAGE: return XLSP_ITEM_LANGUAGE;
    default: return XLSP_ITEM_LOCAL;
    }
}
/* A declaration whose text cannot be told is offered without one. */
static XrXirStatus offer_item(const SemanticFile *file, const XrXirSourceOffer *offer, XrJsonValue *items) {
    uint32_t id = offer->declaration;
    XlspSourceItem item = {.label = offer->name, .kind = XR_COMPLETION_METHOD, .order = XLSP_ITEM_LOCAL};
    LspHoverBuilder detail = {.snapshot = file->snapshot};
    if (id) {
        item.order = offer_order(offer, &file->view->declarations[id - 1]);
        const XrXirStatus status = lsp_target(file->view, &id);
        if (status != XR_XIR_OK) return status;
        const XrXirSourceDeclaration *d = &file->view->declarations[id - 1];
        item.kind = offer_kind(file, d);
        if (offer->member) hover_member(&detail, file->view, d, offer->member, offer->of_object);
        else hover_declaration(&detail, file->view, d);
        if (detail.status == XR_XIR_OK) item.detail = detail.text;
    }
    XrXirStatus status = detail.status;
    if (status == XR_XIR_UNRESOLVED || status == XR_XIR_UNSUPPORTED) status = XR_XIR_OK;
    if (status == XR_XIR_OK && !xlsp_source_item_json(items, &item)) status = XR_XIR_OUT_OF_MEMORY;
    xr_compile_resources_free(detail.text);
    return status;
}
XR_FUNC XrXirStatus xlsp_source_offers_json(const XlspSourceSnapshot *snapshot, XrJsonValue *items) {
    const XrXirSourceOffers *offers = xr_xir_compile_source_snapshot_offers(snapshot->query);
    const XrXirSourceView *view = xr_xir_compile_source_snapshot_view(snapshot->query);
    const SemanticFile file = {.snapshot = snapshot, .view = view, .syntax = lsp_syntax(snapshot, view)};
    XrXirStatus status = offers && file.syntax ? XR_XIR_OK : XR_XIR_BAD_STRUCTURE;
    for (uint32_t i = 0; status == XR_XIR_OK && i < offers->count; ++i) status = offer_item(&file, &offers->items[i], items);
    return status;
}
