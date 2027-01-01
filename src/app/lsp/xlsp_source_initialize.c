/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_initialize.c - One initialize response and workspace transaction
 *
 * KEY CONCEPT:
 *   Explicit workspace folders win, including an empty/null set. A selected
 *   rootUri determines both URI and path; rootPath-only input is encoded by
 *   the same owned Source path boundary used for later folder notifications.
 */
#include "xlsp_source_initialize.h"
#include "xlsp_initialize_result.h"
#include "xlsp_index_pool.h"
#include "../../shared/xr_utf8_core.h"
#include "../../types/xcompile_memory.h"
#include <string.h>

struct XlspSourceInitialize {
    XrCompileResources *index_resources;
    struct XlspSourceIndexStore *index;
    XlspSourceFolders *folders;
    XrJsonValue *result;
    XlspClientSupport client;
};
static XrXirStatus initialize_text(const char *text, size_t length) {
    if (!text || length == SIZE_MAX) return XR_XIR_BAD_STRUCTURE;
    for (size_t at = 0; at < length;) {
        XrUtf8Step step = xr_utf8_core_decode_step((const uint8_t *)text + at, length - at);
        if (step.error != XR_UTF8_OK || !step.scalar) return XR_XIR_BAD_STRUCTURE;
        at += step.consumed;
    }
    return XR_XIR_OK;
}
static XrXirStatus initialize_member(const XrJsonValue *object,
    const char *key, const XrJsonValue **out) {
    if (!object || object->type != XR_JSON_OBJECT || object->as.object.count < 0 ||
        object->as.object.capacity < object->as.object.count ||
        (object->as.object.count && !object->as.object.members)) return XR_XIR_BAD_STRUCTURE;
    const XrJsonValue *found = NULL; size_t length = strlen(key);
    for (int i = 0; i < object->as.object.count; ++i) {
        const XrJsonMember *m = &object->as.object.members[i]; if (!m->value) return XR_XIR_BAD_STRUCTURE;
        XrXirStatus s = initialize_text(m->key, m->key_len); if (s != XR_XIR_OK) return s;
        if (m->key_len == length && !memcmp(m->key, key, length)) {
            if (found) return XR_XIR_BAD_STRUCTURE;
            found = m->value;
        }
    }
    *out = found; return XR_XIR_OK;
}
/* One optional word of the client, found by the names on the way to it. */
static XrXirStatus initialize_find(const XrJsonValue *capabilities, const char *const path[3], const XrJsonValue **out) {
    const XrJsonValue *value = capabilities;
    for (size_t i = 0; i < 3 && path[i]; ++i) {
        const XrJsonValue *next = NULL;
        XrXirStatus status = initialize_member(value, path[i], &next);
        if (status != XR_XIR_OK || !next) return status;
        value = next;
    }
    *out = value;
    return XR_XIR_OK;
}
static XrXirStatus initialize_switch(const XrJsonValue *capabilities, const char *const path[3], bool *out) {
    const XrJsonValue *value = NULL;
    const XrXirStatus status = initialize_find(capabilities, path, &value);
    if (status != XR_XIR_OK || !value) return status;
    if (value->type != XR_JSON_BOOL) return XR_XIR_BAD_STRUCTURE;
    *out = value->as.boolean;
    return XR_XIR_OK;
}
static XrXirStatus initialize_client(const XrJsonValue *params, XlspClientSupport *client) {
    static const char *const actions[3] = {"textDocument", "codeAction", "codeActionLiteralSupport"};
    const XrJsonValue *capabilities = NULL, *literals = NULL;
    XrXirStatus status = initialize_member(params, "capabilities", &capabilities);
    if (status == XR_XIR_OK && !capabilities) status = XR_XIR_BAD_STRUCTURE;
    const struct { const char *path[3]; bool *out; } switches[] = {
        {{"textDocument", "rename", "prepareSupport"}, &client->prepare_rename},
        {{"workspace", "didChangeWatchedFiles", "dynamicRegistration"}, &client->watched_files},
        {{"textDocument", "semanticTokens", "serverCancelSupport"}, &client->tokens_server_cancel},
        {{"window", "workDoneProgress", NULL}, &client->work_done_progress},
        {{"workspace", "inlayHint", "refreshSupport"}, &client->refreshes_hints},
        {{"workspace", "codeLens", "refreshSupport"}, &client->refreshes_lenses},
        {{"workspace", "semanticTokens", "refreshSupport"}, &client->refreshes_tokens},
    };
    for (size_t i = 0; status == XR_XIR_OK && i < sizeof(switches) / sizeof(*switches); ++i)
        status = initialize_switch(capabilities, switches[i].path, switches[i].out);
    if (status == XR_XIR_OK) status = initialize_find(capabilities, actions, &literals);
    client->code_actions = literals && literals->type == XR_JSON_OBJECT;
    return status;
}
static bool initialize_unstarted(const XrLspServer *server) {
    return !server->initialized && !server->shutdown_received && !server->exit_received &&
        !server->workspace_folder_count && !server->index_pool;
}
/* These typed stack views borrow only during the synchronous decoder call;
 * the returned transaction copies every selected client byte. */
static XrXirStatus initialize_folder_array(XrCompileResources *r, const XrLspServer *server,
    const XrJsonValue *folders, XlspSourceFolders **out) {
    XrJsonValue added = *folders, removed = {.type = XR_JSON_ARRAY};
    XrJsonMember events[] = {{"removed", 7, &removed}, {"added", 5, &added}};
    XrJsonValue event = {.type = XR_JSON_OBJECT}; event.as.object.members = events; event.as.object.count = event.as.object.capacity = 2;
    XrJsonMember params[] = {{"event", 5, &event}};
    XrJsonValue root = {.type = XR_JSON_OBJECT}; root.as.object.members = params; root.as.object.count = root.as.object.capacity = 1;
    return xlsp_source_folders_read(r, server, &root, out);
}
static XrXirStatus initialize_root(XrCompileResources *r, const XrLspServer *server,
    const XrJsonValue *uri, XlspSourceFolders **out) {
    XrJsonValue selected = *uri, name = {.type = XR_JSON_STRING, .string_len = 4}; name.as.string = "root";
    XrJsonMember fields[] = {{"uri", 3, &selected}, {"name", 4, &name}};
    XrJsonValue folder = {.type = XR_JSON_OBJECT}; folder.as.object.members = fields; folder.as.object.count = folder.as.object.capacity = 2;
    XrJsonValue *items[] = {&folder}; XrJsonValue array = {.type = XR_JSON_ARRAY};
    array.as.array.items = items; array.as.array.count = array.as.array.capacity = 1;
    return initialize_folder_array(r, server, &array, out);
}
static XrXirStatus initialize_path(XrCompileResources *r, const XrLspServer *server,
    const XrJsonValue *path, XlspSourceFolders **out) {
    if (path->string_len == SIZE_MAX) return XR_XIR_OVERFLOW;
    char *copy = NULL, *encoded = NULL;
    XrXirStatus s = xir_compile_resource_status(xr_compile_resources_alloc(r, path->string_len + 1, (void **)&copy));
    if (s == XR_XIR_OK) { memcpy(copy, path->as.string, path->string_len); copy[path->string_len] = 0; s = xlsp_index_file_uri(r, copy, &encoded); }
    if (s == XR_XIR_OK) {
        XrJsonValue uri = {.type = XR_JSON_STRING, .string_len = strlen(encoded)};
        uri.as.string = encoded; s = initialize_root(r, server, &uri, out);
    }
    xr_compile_resources_free(encoded); xr_compile_resources_free(copy); return s;
}
static XrXirStatus initialize_folders(XrCompileResources *r, const XrLspServer *server,
    const XrJsonValue *params, XlspSourceFolders **out) {
    const XrJsonValue *folders = NULL, *uri = NULL, *path = NULL;
    XrXirStatus s = initialize_member(params, "workspaceFolders", &folders);
    if (s == XR_XIR_OK) s = initialize_member(params, "rootUri", &uri);
    if (s == XR_XIR_OK) s = initialize_member(params, "rootPath", &path);
    const XrJsonValue *strings[] = {uri, path};
    for (size_t i = 0; i < 2 && s == XR_XIR_OK; ++i) if (strings[i] && strings[i]->type != XR_JSON_NULL) {
        if (strings[i]->type != XR_JSON_STRING) s = XR_XIR_BAD_STRUCTURE;
        else s = initialize_text(strings[i]->as.string, strings[i]->string_len);
    }
    if (s != XR_XIR_OK) return s;
    XrJsonValue empty = {.type = XR_JSON_ARRAY};
    if (folders) return initialize_folder_array(r, server, folders->type == XR_JSON_NULL ? &empty : folders, out);
    if (uri) return uri->type == XR_JSON_NULL ? initialize_folder_array(r, server, &empty, out) : initialize_root(r, server, uri, out);
    if (path && path->type != XR_JSON_NULL) return initialize_path(r, server, path, out);
    return initialize_folder_array(r, server, &empty, out);
}
XR_FUNC void xlsp_source_initialize_free(XlspSourceInitialize *owner) {
    if (!owner) return;
    xjson_free(owner->result); xlsp_source_folders_free(owner->folders); xr_compile_resources_free(owner);
}
XR_FUNC XrXirStatus xlsp_source_initialize_prepare(XrCompileResources *r, const XrLspServer *server,
    const XrJsonValue *params, XlspSourceInitialize **out) {
    if (!r || !server || !out || *out || !server->source_index || !server->index_resources) return XR_XIR_BAD_STRUCTURE;
    if (!initialize_unstarted(server)) return XR_XIR_BAD_STAGE;
    XlspSourceInitialize *owner = NULL;
    XrXirStatus s = xir_compile_resource_status(xr_compile_resources_calloc(r, 1, sizeof(*owner), (void **)&owner));
    if (s != XR_XIR_OK) return s;
    owner->index = server->source_index; owner->index_resources = server->index_resources;
    s = initialize_client(params, &owner->client);
    if (s == XR_XIR_OK) s = initialize_folders(r, server, params, &owner->folders);
    if (s == XR_XIR_OK) { owner->result = xlsp_initialize_result(&owner->client); if (!owner->result) s = XR_XIR_OUT_OF_MEMORY; }
    if (s == XR_XIR_OK) *out = owner; else xlsp_source_initialize_free(owner);
    return s;
}
XR_FUNC XrXirStatus xlsp_source_initialize_commit(XlspSourceInitialize *owner, XrLspServer *server, XrJsonValue **out) {
    if (!owner || !server || !out || *out) return XR_XIR_BAD_STRUCTURE;
    if (!owner->result) return XR_XIR_BAD_STAGE;
    if (!initialize_unstarted(server) || owner->index != server->source_index || owner->index_resources != server->index_resources) return XR_XIR_UNRESOLVED;
    bool changed = false;
    XrXirStatus s = xlsp_source_folders_commit(owner->folders, server, &changed);
    if (s != XR_XIR_OK) return s;
    server->client = owner->client; server->initialized = true; *out = owner->result; owner->result = NULL; return XR_XIR_OK;
}
