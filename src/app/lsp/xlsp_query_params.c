/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_query_params.c - One table says which fields a query needs
 */
#include "xlsp_query_params.h"
#include "../../base/xchecks.h"
#include <string.h>

enum {
    PARAM_DOCUMENT = 1 << 0,
    PARAM_ITEM = 1 << 1,
    PARAM_POSITION = 1 << 2,
    PARAM_POSITIONS = 1 << 3,
    PARAM_RANGE = 1 << 4,
    PARAM_CONTEXT = 1 << 5,
    PARAM_OPTIONS = 1 << 6,
    PARAM_TRIGGER = 1 << 7,
    PARAM_NAME = 1 << 8,
    PARAM_SEARCH = 1 << 9,
    PARAM_FORMER = 1 << 10,
    PARAM_PLACE = PARAM_DOCUMENT | PARAM_POSITION
};
static const unsigned query_fields[] = {
    [XLSP_QUERY_DEFINITION] = PARAM_PLACE,
    [XLSP_QUERY_REFERENCES] = PARAM_PLACE | PARAM_CONTEXT,
    [XLSP_QUERY_HIGHLIGHTS] = PARAM_PLACE,
    [XLSP_QUERY_HOVER] = PARAM_PLACE,
    [XLSP_QUERY_SIGNATURE] = PARAM_PLACE,
    [XLSP_QUERY_CALL_PREPARE] = PARAM_PLACE,
    [XLSP_QUERY_CALL_INCOMING] = PARAM_ITEM,
    [XLSP_QUERY_CALL_OUTGOING] = PARAM_ITEM,
    [XLSP_QUERY_TYPE_PREPARE] = PARAM_PLACE,
    [XLSP_QUERY_TYPE_SUPERTYPES] = PARAM_ITEM,
    [XLSP_QUERY_TYPE_SUBTYPES] = PARAM_ITEM,
    [XLSP_QUERY_CODE_LENS] = PARAM_DOCUMENT,
    [XLSP_QUERY_RENAME] = PARAM_PLACE | PARAM_NAME,
    [XLSP_QUERY_PREPARE_RENAME] = PARAM_PLACE,
    [XLSP_QUERY_SEMANTIC_FULL] = PARAM_DOCUMENT,
    [XLSP_QUERY_SEMANTIC_DELTA] = PARAM_DOCUMENT | PARAM_FORMER,
    [XLSP_QUERY_SEMANTIC_RANGE] = PARAM_DOCUMENT | PARAM_RANGE,
    [XLSP_QUERY_DOCUMENT_LINKS] = PARAM_DOCUMENT,
    [XLSP_QUERY_FOLDING] = PARAM_DOCUMENT,
    [XLSP_QUERY_SELECTION] = PARAM_DOCUMENT | PARAM_POSITIONS,
    [XLSP_QUERY_DOCUMENT_SYMBOLS] = PARAM_DOCUMENT,
    [XLSP_QUERY_FORMATTING] = PARAM_DOCUMENT | PARAM_OPTIONS,
    [XLSP_QUERY_ON_TYPE] = PARAM_PLACE | PARAM_OPTIONS | PARAM_TRIGGER,
    [XLSP_QUERY_WORKSPACE_SYMBOLS] = PARAM_SEARCH,
    [XLSP_QUERY_COMPLETION] = PARAM_PLACE,
    [XLSP_QUERY_INLAY] = PARAM_DOCUMENT | PARAM_RANGE,
};
XR_STATIC_ASSERT(sizeof(query_fields) / sizeof(query_fields[0]) == XLSP_QUERY_COUNT, "every query needs its fields");

static const XrJsonValue *params_member(const XrJsonValue *object, const char *key) {
    if (!object || object->type != XR_JSON_OBJECT) return NULL;
    size_t length = strlen(key);
    for (int i = 0; i < object->as.object.count; ++i) {
        const XrJsonMember *member = &object->as.object.members[i];
        if (member->key_len == length && !memcmp(member->key, key, length)) return member->value;
    }
    return NULL;
}
static bool params_text(const XrJsonValue *object, const char *key, const char **text, size_t *length) {
    const XrJsonValue *value = params_member(object, key);
    if (!value || value->type != XR_JSON_STRING || memchr(value->as.string, 0, value->string_len)) return false;
    *text = value->as.string;
    *length = value->string_len;
    return true;
}
static bool params_bool(const XrJsonValue *object, const char *key, bool *output) {
    const XrJsonValue *value = params_member(object, key);
    if (!value || value->type != XR_JSON_BOOL) return false;
    *output = value->as.boolean;
    return true;
}
/* The protocol limits every unsigned number to 31 bits. */
static bool params_number(const XrJsonValue *object, const char *key, uint32_t *output) {
    const XrJsonValue *value = params_member(object, key);
    if (!value || value->type != XR_JSON_NUMBER || !value->is_integer || value->as.integer < 0 ||
        value->as.integer > INT32_MAX) return false;
    *output = (uint32_t)value->as.integer;
    return true;
}
static bool params_position(const XrJsonValue *value, XrLspPosition *output) {
    return params_number(value, "line", &output->line) && params_number(value, "character", &output->character);
}
static bool params_range(const XrJsonValue *value, XrLspRange *output) {
    return params_position(params_member(value, "start"), &output->start) &&
        params_position(params_member(value, "end"), &output->end) &&
        (output->start.line < output->end.line ||
            (output->start.line == output->end.line && output->start.character <= output->end.character));
}
static bool params_positions(const XrJsonValue *value, const XrJsonValue **output) {
    if (!value || value->type != XR_JSON_ARRAY) return false;
    for (int i = 0; i < value->as.array.count; ++i) {
        XrLspPosition position = {0};
        if (!params_position(value->as.array.items[i], &position)) return false;
    }
    *output = value;
    return true;
}
static bool params_options(const XrJsonValue *value, XlspQueryParams *output) {
    uint32_t size = 0;
    if (!params_number(value, "tabSize", &size) || !size) return false;
    output->tab_size = (int)size;
    return params_bool(value, "insertSpaces", &output->insert_spaces);
}
static bool params_trigger(const XrJsonValue *params, char *output) {
    const char *text = NULL;
    size_t length = 0;
    if (!params_text(params, "ch", &text, &length) || length != 1 || !strchr("};\n", text[0])) return false;
    *output = text[0];
    return true;
}
XR_FUNC bool xlsp_query_params_decode(XlspQueryKind kind, const XrJsonValue *params, XlspQueryParams *output) {
    XR_DCHECK((unsigned)kind < XLSP_QUERY_COUNT && output, "a decoder needs a known query and a receiver");
    unsigned fields = query_fields[kind];
    XlspQueryParams read = {0};
    const XrJsonValue *file = params_member(params, fields & PARAM_ITEM ? "item" : "textDocument");
    if ((fields & (PARAM_DOCUMENT | PARAM_ITEM)) && !params_text(file, "uri", &read.uri, &read.uri_length)) return false;
    if ((fields & PARAM_POSITION) && !params_position(params_member(params, "position"), &read.position)) return false;
    if ((fields & PARAM_POSITIONS) && !params_positions(params_member(params, "positions"), &read.positions)) return false;
    if ((fields & PARAM_RANGE) && !params_range(params_member(params, "range"), &read.range)) return false;
    if ((fields & PARAM_CONTEXT) &&
        !params_bool(params_member(params, "context"), "includeDeclaration", &read.include_declaration)) return false;
    if ((fields & PARAM_OPTIONS) && !params_options(params_member(params, "options"), &read)) return false;
    if ((fields & PARAM_TRIGGER) && !params_trigger(params, &read.trigger)) return false;
    if ((fields & PARAM_NAME) &&
        !(params_text(params, "newName", &read.text, &read.text_length) && read.text_length)) return false;
    if ((fields & PARAM_SEARCH) && !params_text(params, "query", &read.text, &read.text_length)) return false;
    if ((fields & PARAM_FORMER) && !params_text(params, "previousResultId", &read.text, &read.text_length)) return false;
    *output = read;
    return true;
}
/* The empty kind stands for every kind. */
static bool params_kinds(const XrJsonValue *only, bool *fixes) {
    *fixes = !only;
    if (!only) return true;
    if (only->type != XR_JSON_ARRAY) return false;
    for (int i = 0; i < only->as.array.count; ++i) {
        const XrJsonValue *kind = only->as.array.items[i];
        if (!kind || kind->type != XR_JSON_STRING) return false;
        *fixes = *fixes || !kind->string_len || !strcmp(kind->as.string, "quickfix");
    }
    return true;
}
XR_FUNC bool xlsp_code_action_params_decode(const XrJsonValue *params, XlspQueryParams *output, bool *fixes) {
    const XrJsonValue *context = params_member(params, "context");
    *output = (XlspQueryParams){0};
    return params_text(params_member(params, "textDocument"), "uri", &output->uri, &output->uri_length) &&
        params_range(params_member(params, "range"), &output->range) && context && context->type == XR_JSON_OBJECT &&
        params_kinds(params_member(context, "only"), fixes);
}
