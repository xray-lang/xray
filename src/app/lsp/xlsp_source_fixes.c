/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_fixes.c - Keeps the fixes of a check and says them to an editor
 */
#include "xlsp_source_fixes.h"
#include "xlsp_index_json.h"
#include "../../base/xmalloc.h"

static void fix_free(XlspSourceFix *fix) {
    xr_free(fix->uri);
    xr_free(fix->message);
    xr_free(fix->title);
    xr_free(fix->target);
    xr_free(fix->text);
}
XR_FUNC void xlsp_source_fixes_free(XlspSourceFixes *fixes) {
    for (size_t i = 0; i < fixes->count; ++i) fix_free(&fixes->items[i]);
    xr_free(fixes->items);
    *fixes = (XlspSourceFixes){0};
}
XR_FUNC bool xlsp_source_fixes_add(XlspSourceFixes *fixes, const XlspSourceFix *fix) {
    if (fixes->count == fixes->capacity) {
        const size_t capacity = fixes->capacity ? fixes->capacity * 2 : 8;
        XlspSourceFix *items = xr_realloc(fixes->items, capacity * sizeof(*items));
        if (!items) return false;
        fixes->items = items;
        fixes->capacity = capacity;
    }
    XlspSourceFix own = *fix;
    own.uri = xr_strdup(fix->uri);
    own.message = xr_strdup(fix->message);
    own.title = xr_strdup(fix->title);
    own.target = xr_strdup(fix->target);
    own.text = xr_strdup(fix->text);
    if (!own.uri || !own.message || !own.title || !own.target || !own.text) {
        fix_free(&own);
        return false;
    }
    fixes->items[fixes->count++] = own;
    return true;
}

// ---------------------------------------------------------------------------
// Answers
// ---------------------------------------------------------------------------

/* Takes over the item, which is NULL when it could not be built. */
static bool fix_push(XrJsonValue *list, XrJsonValue *item) {
    if (item && xjson_array_push(list, item)) return true;
    xjson_free(item);
    return false;
}
static XrJsonValue *fix_finish(XrJsonValue *object, bool built) {
    if (built) return object;
    xjson_free(object);
    return NULL;
}
static XrJsonValue *fix_list(XrJsonValue *item) {
    XrJsonValue *list = xjson_new_array();
    if (!list) xjson_free(item);
    return fix_finish(list, list && fix_push(list, item));
}
XR_FUNC XrJsonValue *xlsp_source_mistake_json(XrLspRange range, const char *message) {
    XrJsonValue *item = xjson_new_object();
    return fix_finish(item, item && index_json_member(item, "range", index_json_range(range)) &&
        index_json_member(item, "severity", xjson_new_number(1)) &&
        index_json_member(item, "source", xjson_new_string("xray")) &&
        index_json_member(item, "message", xjson_new_string(message)));
}
static XrJsonValue *fix_edit(const XlspSourceFix *fix) {
    XrJsonValue *item = xjson_new_object();
    return fix_finish(item, item && index_json_member(item, "range", index_json_range(fix->place)) &&
        index_json_member(item, "newText", xjson_new_string(fix->text)));
}
static XrJsonValue *fix_identity(const XlspSourceFix *fix) {
    XrJsonValue *item = xjson_new_object();
    return fix_finish(item, item && index_json_member(item, "uri", xjson_new_string(fix->target)) &&
        index_json_member(item, "version", fix->open ? xjson_new_number(fix->version) : xjson_new_null()));
}
static XrJsonValue *fix_document(const XlspSourceFix *fix) {
    XrJsonValue *item = xjson_new_object();
    return fix_finish(item, item && index_json_member(item, "textDocument", fix_identity(fix)) &&
        index_json_member(item, "edits", fix_list(fix_edit(fix))));
}
static XrJsonValue *fix_change(const XlspSourceFix *fix) {
    XrJsonValue *item = xjson_new_object();
    return fix_finish(item, item && index_json_member(item, "documentChanges", fix_list(fix_document(fix))));
}
static XrJsonValue *fix_action(const XlspSourceFix *fix) {
    XrJsonValue *item = xjson_new_object();
    return fix_finish(item, item && index_json_member(item, "title", xjson_new_string(fix->title)) &&
        index_json_member(item, "kind", xjson_new_string("quickfix")) &&
        index_json_member(item, "diagnostics", fix_list(xlsp_source_mistake_json(fix->range, fix->message))) &&
        index_json_member(item, "isPreferred", xjson_new_bool(true)) &&
        index_json_member(item, "edit", fix_change(fix)));
}
static bool fix_before(XrLspPosition a, XrLspPosition b) {
    return a.line < b.line || (a.line == b.line && a.character < b.character);
}
/* A mistake has only the place where it starts. One that starts in the range is
 * meant; where none does, it is the last one before the cursor in its line, and
 * then the first one behind it. Narrows the range to that place. */
static void fix_range(const XlspSourceFixes *fixes, const char *uri, XrLspRange *range) {
    const XrLspPosition *before = NULL, *behind = NULL;
    for (size_t i = 0; i < fixes->count; ++i) {
        const XrLspPosition *at = &fixes->items[i].range.start;
        if (strcmp(fixes->items[i].uri, uri)) continue;
        if (!fix_before(*at, range->start) && !fix_before(range->end, *at)) return;
        if (at->line == range->start.line && fix_before(*at, range->start) && (!before || fix_before(*before, *at))) before = at;
        if (at->line == range->end.line && fix_before(range->end, *at) && (!behind || fix_before(*at, *behind))) behind = at;
    }
    if (before || behind) range->start = range->end = before ? *before : *behind;
}
XR_FUNC XrXirStatus xlsp_source_fixes_json(const XlspSourceFixes *fixes, const char *uri, XrLspRange range, XrJsonValue **output) {
    XrJsonValue *list = xjson_new_array();
    bool built = list != NULL;
    fix_range(fixes, uri, &range);
    for (size_t i = 0; built && i < fixes->count; ++i) {
        const XlspSourceFix *fix = &fixes->items[i];
        if (strcmp(fix->uri, uri) || fix_before(fix->range.start, range.start) || fix_before(range.end, fix->range.start)) continue;
        built = fix_push(list, fix_action(fix));
    }
    *output = fix_finish(list, built);
    return built ? XR_XIR_OK : XR_XIR_OUT_OF_MEMORY;
}
