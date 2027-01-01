/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_handlers_textdoc.c - Opening, editing and closing a document
 */
#include "xlsp_handlers_textdoc.h"
#include "xlsp_document_notification.h"
#include "xlsp_server.h"
#include "xlsp_workspace.h"

XR_FUNC void xlsp_handle_td_did_open(XrLspServer *server, XrJsonValue *params) {
    XlspDocumentNotification input = {0};
    XrXirStatus status = xlsp_document_notification_decode(params, XLSP_DOCUMENT_NOTIFICATION_OPEN, &input);
    if (status == XR_XIR_OK) {
        XlspSourceDocument document = {input.uri->as.string, input.text->as.string,
            input.uri->string_len, input.text->string_len, input.version};
        status = xlsp_document_open(server, &document);
    }
    if (status != XR_XIR_OK) lsp_log("A document was not opened (status %u)", (unsigned)status);
}

XR_FUNC void xlsp_handle_td_did_change(XrLspServer *server, XrJsonValue *params) {
    XlspDocumentNotification input = {0};
    XrXirStatus status = xlsp_document_notification_decode(params, XLSP_DOCUMENT_NOTIFICATION_CHANGE, &input);
    if (status == XR_XIR_OK) {
        XrLspDocument *doc = xlsp_document_get(server, input.uri->as.string);
        if (!doc) return;
        status = xlsp_document_apply_changes(doc, input.changes, input.version);
    }
    /* Later edits would be applied to a text that the client does not have. */
    if (status != XR_XIR_OK) xlsp_server_fail(server, "an edit cannot be applied", (unsigned)status);
}

XR_FUNC void xlsp_handle_td_did_close(XrLspServer *server, XrJsonValue *params) {
    XlspDocumentNotification input = {0};
    XrXirStatus status = xlsp_document_notification_decode(params, XLSP_DOCUMENT_NOTIFICATION_CLOSE, &input);
    if (status != XR_XIR_OK) lsp_log("A document was not closed (status %u)", (unsigned)status);
    else if (xlsp_document_close(server, input.uri->as.string))
        xlsp_workspace_index_file(server, input.uri->as.string);
}
