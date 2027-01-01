/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xmcp_tools_source_query.c - Where a text that a client sent declares a name
 *
 * KEY CONCEPT:
 *   Mistakes of the text do not matter here. A name that the text declares
 *   several times gets no answer, because any choice would be a guess.
 */
#include "xmcp_json.h"
#include "xmcp_tools_internal.h"
#include "xmcp_source.h"
#include "xmcp_server.h"
#include <string.h>

/* The declarations that `name` has in the text itself; the last one is `found`. */
static uint32_t source_declarations(const XrXirTreeFactsView *view, uint32_t text, const char *name,
    const XrXirTreeFactsDeclaration **found) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < view->declaration_count; ++i) {
        const XrXirTreeFactsDeclaration *d = &view->declarations[i];
        if (d->range.module != text || !d->name || strcmp(d->name, name)) continue;
        *found = d;
        ++count;
    }
    return count;
}

XR_FUNC XrJsonValue *xmcp_tool_source_definition(XmcpServer *server, XrJsonValue *arguments) {
    XrJsonValue *text = xjson_get(arguments, "code");
    XrJsonValue *identity = xjson_get(arguments, "moduleId");
    XrJsonValue *name = xjson_get(arguments, "symbol");
    if (!xjson_is_string(text) || !text->string_len || !xjson_is_string(name) || !name->string_len)
        return xmcp_make_error_result("Error: source definition requires nonempty code and symbol");
    if (!xjson_is_string(identity) || !identity->string_len ||
        memchr(identity->as.string, 0, identity->string_len) || memchr(name->as.string, 0, name->string_len))
        return xmcp_make_error_result("Error: source definition requires a valid explicit moduleId and symbol");
    XrCompileResourceLimits limits = xmcp_source_default_limits();
    XrXirCompileContext context = {NULL, xr_xir_compile_default_limits()};
    XrCompileRequestControl control = {0};
    XrCompileResourceStatus created = xmcp_request_control_init(server, 0, &control);
    if (created == XR_COMPILE_RESOURCE_OK) created = xr_compile_resources_new(&limits, &context.resources);
    XrXirTreeFacts *facts = NULL;
    uint32_t module = 0;
    const XmcpSourceRequest request = {text->as.string, text->string_len, identity->as.string, &context, &control};
    const XrXirStatus status = created == XR_COMPILE_RESOURCE_OK ? xmcp_source_query(&request, &facts, &module) :
        xmcp_source_resource_status(created);
    const bool answered = status == XR_XIR_OK;
    const XrXirTreeFactsDeclaration *selected = NULL;
    const uint32_t matches = answered ?
        source_declarations(xr_xir_tree_facts_view(facts), module, name->as.string, &selected) : 0;
    const bool found = matches == 1;
    const char *message = !answered ? "Source text was not read" : matches > 1 ? "Source symbol is ambiguous" :
        !found ? "Source symbol was not found" : selected->signature ? selected->signature : selected->name;
    XrJsonValue *s = xjson_new_object();
    XMCP_JSON_STRING(s, "symbol", name->as.string);
    XMCP_JSON_STRING(s, "kind", "source");
    XMCP_JSON_BOOL(s, "found", found);
    XMCP_JSON_STRING(s, "content", message);
    XMCP_JSON_INT(s, "sourceStatus", status);
    if (found) {
        const XrXirSourceRange range = xr_xir_tree_facts_syntax(facts)->declarations[selected->id - 1].name;
        XMCP_JSON_INT(s, "line", range.line); XMCP_JSON_INT(s, "column", range.column);
        XMCP_JSON_INT(s, "endLine", range.end_line); XMCP_JSON_INT(s, "endColumn", range.end_column);
        XMCP_JSON_STRING(s, "moduleId", identity->as.string);
    }
    XrJsonValue *result = xmcp_make_text_structured_result(message, s, !answered || matches > 1);
    xr_xir_tree_facts_free(facts);
    xr_compile_resources_release(context.resources);
    return xmcp_json_finish(result);
}
