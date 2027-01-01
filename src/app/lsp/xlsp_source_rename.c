/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_rename.c - Edit the places of a name and try the edited programs
 */
#include "xlsp_source_rename.h"
#include "xlsp_index_json.h"
#include "xlsp_source_workspace_internal.h"
#include "../../base/xarena.h"
#include "../../frontend/lexer/xlex.h"
#include "../../shared/xr_utf8_core.h"
#include "../../toolchain/xcompiler_arena_backing.h"
#include "../../toolchain/xcompiler_session.h"
#include "../../types/xcompile_memory.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>

typedef struct RenameEdit {
    size_t document, start, end; // Bytes of its text
    XrLspRange range;
    /* A word that stands for two things goes on naming the other one. */
    const char *before, *after; // Beside the new name; NULL for none
    const char *separator;
} RenameEdit;
typedef struct RenameWork {
    const XlspSourceRename *request;
    XrCompileResources *resources;
    const char *former; // The name as it is now
    char *replacement;
    RenameEdit *edits;
    size_t count, capacity;
    bool declared; // One of the edits is where the name is declared
} RenameWork;

static const XrXirTreeFactsDeclaration *rename_declaration(const XlspSourceRename *request) {
    return &xlsp_source_bindings_view(request->bindings, request->named.program)->declarations[request->named.declaration - 1];
}
static const char unsafe_name[] = "this name cannot be changed safely";

static XrXirStatus rename_alloc(RenameWork *w, size_t size, void *output) {
    return xir_compile_resource_status(xr_compile_resources_alloc(w->resources, size, output));
}

// ---------------------------------------------------------------------------
// The new name
// ---------------------------------------------------------------------------

static XrXirStatus rename_scan(RenameWork *w, XrCompilerSession *session, size_t length, bool *name) {
    XrCompileState *state = xr_compile_session_compile_state(session);
    XrArenaBacking backing;
    XrArena arena = {0};
    Scanner scanner = {0};
    if (xr_compiler_arena_state_backing(state, &backing) != XR_ARENA_OK) return XR_XIR_BAD_STRUCTURE;
    (void)xr_arena_open(&arena, XR_ARENA_SEGMENT_SIZE, &backing);
    XrCompileResourceStatus status = xr_compiler_arena_capture_status(&arena, state);
    if (status == XR_COMPILE_RESOURCE_OK) status = xr_compile_scanner_open(&scanner, state, &arena, w->replacement, NULL);
    if (status == XR_COMPILE_RESOURCE_OK) {
        const Token token = xr_scanner_scan(&scanner), end = xr_scanner_scan(&scanner);
        *name = token.type == TK_NAME && token.start == w->replacement && token.length == (int)length && end.type == TK_EOF;
        status = xr_compile_state_status(state);
    }
    xr_arena_destroy(&arena);
    return xir_compile_resource_status(status);
}
static XrXirStatus rename_replacement(RenameWork *w, bool *name) {
    const char *text = w->request->replacement;
    const size_t length = w->request->replacement_length;
    *name = false;
    if (!text || !length || length > INT_MAX || memchr(text, 0, length) ||
        xr_utf8_core_scan_strict((const uint8_t *)text, length).byte_offset != length) return XR_XIR_OK;
    XrXirStatus status = rename_alloc(w, length + 1, &w->replacement);
    if (status != XR_XIR_OK) return status;
    memcpy(w->replacement, text, length);
    w->replacement[length] = '\0';
    XrCompilerSession *session = NULL;
    status = xir_compile_resource_status(xr_compile_session_new(w->resources, &session));
    if (status == XR_XIR_OK) status = rename_scan(w, session, length, name);
    xr_compile_session_free(session);
    return status;
}

// ---------------------------------------------------------------------------
// Edits
// ---------------------------------------------------------------------------

static XrXirStatus rename_add(RenameWork *w, RenameEdit edit) {
    if (w->count == w->capacity) {
        const size_t next = w->capacity ? w->capacity * 2 : 16;
        if (next > SIZE_MAX / sizeof(edit)) return XR_XIR_BUDGET;
        XrXirStatus status = xir_compile_resource_status(
            xr_compile_resources_resize(w->resources, (void **)&w->edits, next * sizeof(edit)));
        if (status != XR_XIR_OK) return status;
        w->capacity = next;
    }
    w->edits[w->count++] = edit;
    return XR_XIR_OK;
}
static XrXirStatus rename_place(void *owner, const XlspSourcePlace *place) {
    RenameWork *w = owner;
    const XlspSourceBindings *bindings = w->request->bindings;
    const size_t document = xlsp_source_bindings_document(bindings, place->means.program, place->range.module);
    const size_t length = strlen(w->former);
    RenameEdit edit = {.document = document};
    if (document == SIZE_MAX || place->range.end_line != place->range.line) return XR_XIR_UNSUPPORTED;
    XrXirStatus status = xlsp_source_bindings_offset(bindings, document, place->range, &edit.start);
    if (status == XR_XIR_OK) status = xlsp_source_bindings_range(bindings, document, place->range, &edit.range);
    if (status != XR_XIR_OK) return status;
    /* An operator that runs a method has no name to change. */
    const XlspSourceDocument *text = &w->request->corpus->documents[document];
    edit.end = edit.start + (size_t)(place->range.end_column - place->range.column);
    if (edit.end - edit.start != length || memcmp(text->text + edit.start, w->former, length)) return XR_XIR_UNSUPPORTED;
    bool pattern = false;
    const XrXirSourceSyntaxView *syntax = xlsp_source_bindings_syntax(bindings, place->means.program);
    const uint32_t local = xlsp_source_shared_word(syntax, place->range, &pattern);
    if (local == place->means.declaration) edit.before = w->former;
    else if (local) edit.after = w->former;
    edit.separator = pattern ? ": " : " as ";
    w->declared |= place->declares;
    return rename_add(w, edit);
}
/* `import "./parts"` has no token for the name `parts`, and gets one. */
static XrXirStatus rename_module(RenameWork *w, size_t program) {
    const XlspSourceRename *request = w->request;
    const XlspSourceBindings *bindings = request->bindings;
    const size_t name = xlsp_source_names_of(request->names, request->named);
    const XrXirSourceSyntaxView *syntax = xlsp_source_bindings_syntax(bindings, program);
    for (uint32_t i = 0; i < syntax->marker_count; ++i) {
        const XrXirSourceMarker *marker = &syntax->markers[i];
        if (marker->role != XR_XIR_SOURCE_MARKER_IMPORT_IMPLICIT ||
            xlsp_source_names_of(request->names, (XlspSourceNamed){program, marker->declaration}) != name) continue;
        RenameEdit edit = {.document = xlsp_source_bindings_document(bindings, program, marker->range.module),
            .before = "", .separator = " as "};
        if (edit.document == SIZE_MAX) return XR_XIR_UNSUPPORTED;
        XrXirStatus status = xlsp_source_bindings_offset(bindings, edit.document, marker->range, &edit.start);
        if (status == XR_XIR_OK) status = xlsp_source_bindings_range(bindings, edit.document, marker->range, &edit.range);
        edit.end = edit.start;
        w->declared = true;
        return status == XR_XIR_OK ? rename_add(w, edit) : status;
    }
    return XR_XIR_OK;
}
static int rename_order(const void *left, const void *right) {
    const RenameEdit *a = left, *b = right;
    if (a->document != b->document) return a->document < b->document ? -1 : 1;
    return (a->start > b->start) - (a->start < b->start);
}
/* The word `init` is what makes a method the constructor. */
static bool rename_fixed(const XlspSourceRename *request) {
    const XrXirTreeFactsDeclaration *d = rename_declaration(request);
    const XrXirSourceSyntaxView *syntax = xlsp_source_bindings_syntax(request->bindings, request->named.program);
    return !d->name ||
        (syntax->declarations[request->named.declaration - 1].role == XR_XIR_SOURCE_SYNTAX_METHOD && !strcmp(d->name, "init"));
}
/* Each place once, in the order of the texts. */
static XrXirStatus rename_collect(RenameWork *w) {
    const XlspSourceRename *request = w->request;
    w->former = rename_declaration(request)->name;
    if (rename_fixed(request)) return XR_XIR_UNSUPPORTED;
    XrXirStatus status = xlsp_source_names_places(
        request->names, xlsp_source_names_of(request->names, request->named), false, rename_place, w);
    for (size_t p = 0; p < xlsp_source_bindings_count(request->bindings) && status == XR_XIR_OK; ++p)
        status = rename_module(w, p);
    if (status != XR_XIR_OK) return status;
    if (!w->declared) return XR_XIR_UNSUPPORTED;
    qsort(w->edits, w->count, sizeof(*w->edits), rename_order);
    size_t kept = 1;
    for (size_t i = 1; i < w->count; ++i)
        if (rename_order(&w->edits[kept - 1], &w->edits[i])) w->edits[kept++] = w->edits[i];
    w->count = kept;
    return XR_XIR_OK;
}
static size_t rename_write(char *output, size_t used, const char *text) {
    const size_t length = text ? strlen(text) : 0;
    if (output && length) memcpy(output + used, text, length);
    return used + length;
}
/* What takes the place of the token; the length alone without an output. */
static size_t rename_text(const RenameWork *w, const RenameEdit *edit, char *output, size_t used) {
    used = rename_write(output, used, edit->before);
    used = rename_write(output, used, edit->before ? edit->separator : NULL);
    used = rename_write(output, used, w->replacement);
    used = rename_write(output, used, edit->after ? edit->separator : NULL);
    return rename_write(output, used, edit->after);
}

// ---------------------------------------------------------------------------
// The edited programs
// ---------------------------------------------------------------------------

/* Takes the edits from AT on that belong to one document. */
static XrXirStatus rename_document(RenameWork *w, size_t *at, XlspSourceDocument *document) {
    const size_t index = w->edits[*at].document;
    size_t length = document->length, last = *at;
    for (; last < w->count && w->edits[last].document == index; ++last)
        length += rename_text(w, &w->edits[last], NULL, 0) - (w->edits[last].end - w->edits[last].start);
    char *text = NULL;
    XrXirStatus status = rename_alloc(w, length + 1, &text);
    if (status != XR_XIR_OK) return status;
    size_t used = 0, read = 0;
    for (; *at < last; ++*at) {
        const RenameEdit *edit = &w->edits[*at];
        memcpy(text + used, document->text + read, edit->start - read);
        used = rename_text(w, edit, text, used + edit->start - read);
        read = edit->end;
    }
    memcpy(text + used, document->text + read, document->length - read);
    text[length] = '\0';
    document->text = text;
    document->length = length;
    return XR_XIR_OK;
}
static XrXirStatus rename_try(RenameWork *w, const XlspSourceCorpus *edited, XlspSourceRefusal *refusal) {
    const XlspSourceRename *request = w->request;
    XlspSourceBindings *bindings = NULL;
    XrXirStatus status = xlsp_source_bindings_build(request->context, edited, &bindings, request->control);
    if (status != XR_XIR_OK) return status;
    const bool confuses = xlsp_source_rename_confuses(request, bindings, &refusal->detail);
    xlsp_source_bindings_free(bindings);
    if (confuses) {
        refusal->problem = "the program would not mean the same with the new name";
        return XR_XIR_BAD_VALUE;
    }
    bool breaks = false;
    status = xlsp_source_rename_breaks(request, edited, &breaks, &refusal->detail);
    if (status != XR_XIR_OK || !breaks) return status;
    refusal->problem = "the new name would be a mistake";
    return XR_XIR_BAD_VALUE;
}
static XrXirStatus rename_verify(RenameWork *w, XlspSourceRefusal *refusal) {
    XlspSourceCorpus edited = *w->request->corpus;
    XlspSourceDocument *documents = NULL;
    XrXirStatus status = rename_alloc(w, edited.count * sizeof(*documents), &documents);
    if (status != XR_XIR_OK) return status;
    memcpy(documents, edited.documents, edited.count * sizeof(*documents));
    edited.documents = documents;
    for (size_t i = 0; i < w->count && status == XR_XIR_OK;)
        status = rename_document(w, &i, &documents[w->edits[i].document]);
    if (status == XR_XIR_OK) status = rename_try(w, &edited, refusal);
    for (size_t i = 0; i < edited.count; ++i)
        if (documents[i].text != w->request->corpus->documents[i].text) xr_compile_resources_free((char *)documents[i].text);
    xr_compile_resources_free(documents);
    return status;
}

// ---------------------------------------------------------------------------
// Answers
// ---------------------------------------------------------------------------

static bool rename_push(XrJsonValue *list, XrJsonValue *item) {
    const int count = list->as.array.count;
    if (item) xjson_array_push(list, item);
    if (list->as.array.count == count + 1) return true;
    xjson_free(item);
    return false;
}
static XrJsonValue *rename_edit_json(RenameWork *w, const RenameEdit *edit) {
    const size_t length = rename_text(w, edit, NULL, 0);
    char *text = NULL;
    if (rename_alloc(w, length + 1, &text) != XR_XIR_OK) return NULL;
    (void)rename_text(w, edit, text, 0);
    XrJsonValue *item = xjson_new_object();
    const bool built = item && index_json_member(item, "range", index_json_range(edit->range)) &&
        index_json_member(item, "newText", xjson_new_string_n(text, length));
    xr_compile_resources_free(text);
    if (built) return item;
    xjson_free(item);
    return NULL;
}
static XrJsonValue *rename_document_json(RenameWork *w, size_t *at) {
    const XlspSourceCorpus *corpus = w->request->corpus;
    const size_t index = w->edits[*at].document;
    const XlspSourceDocument *document = &corpus->documents[index];
    XrJsonValue *item = xjson_new_object(), *identity = xjson_new_object(), *edits = xjson_new_array();
    bool built = item && identity && edits &&
        index_json_member(identity, "uri", xjson_new_string_n(document->uri, document->uri_length)) &&
        index_json_member(identity, "version",
            corpus->known_versions[index] ? xjson_new_number((double)document->version) : xjson_new_null());
    for (; built && *at < w->count && w->edits[*at].document == index; ++*at)
        built = rename_push(edits, rename_edit_json(w, &w->edits[*at]));
    if (built) {
        built = index_json_member(item, "textDocument", identity);
        identity = NULL;
    }
    if (built) {
        built = index_json_member(item, "edits", edits);
        edits = NULL;
    }
    xjson_free(identity);
    xjson_free(edits);
    if (built) return item;
    xjson_free(item);
    return NULL;
}
static XrJsonValue *rename_workspace_json(RenameWork *w) {
    XrJsonValue *result = xjson_new_object(), *documents = xjson_new_array();
    bool built = result && documents;
    for (size_t i = 0; built && i < w->count;) built = rename_push(documents, rename_document_json(w, &i));
    if (built) {
        built = index_json_member(result, "documentChanges", documents);
        documents = NULL;
    }
    xjson_free(documents);
    if (built) return result;
    xjson_free(result);
    return NULL;
}
static void rename_free(RenameWork *w) {
    xr_compile_resources_free(w->edits);
    xr_compile_resources_free(w->replacement);
}
/* A type that is not part of the project would lose the method it asks for. */
static bool rename_leaves_outside(const XlspSourceRename *request, XlspSourceDetail *detail) {
    const size_t name = xlsp_source_names_of(request->names, request->named);
    const XlspSourceNamed outside = xlsp_source_names_outside(request->names, name);
    if (!outside.declaration) return false;
    const XrXirTreeFactsView *view = xlsp_source_bindings_view(request->bindings, outside.program);
    const XrXirTreeFactsDeclaration *method = &view->declarations[outside.declaration - 1];
    const char *owner = method->parent ? view->declarations[method->parent - 1].name : NULL;
    const XrXirTreeFactsView *home = xlsp_source_bindings_view(request->bindings, request->named.program);
    const XrXirSourceRange at = rename_declaration(request)->range;
    char words[256];
    snprintf(words, sizeof(words), "`%.80s` is a method that `%.80s` asks for, which does not belong to this project",
        method->name ? method->name : "?", owner ? owner : "?");
    xlsp_source_detail_set(detail, home->modules[at.module].path, at.line, words);
    return true;
}
static XrXirStatus rename_decide(RenameWork *w, XlspSourceRefusal *refusal) {
    bool name = false;
    XrXirStatus status = rename_replacement(w, &name);
    if (status == XR_XIR_OK && !name) {
        refusal->problem = "the new name is not an identifier";
        return XR_XIR_BAD_VALUE;
    }
    if (status == XR_XIR_OK) status = rename_collect(w);
    if (xlsp_source_language_status(status)) refusal->problem = "no name of this project stands here";
    if (status != XR_XIR_OK) return status;
    if (!strcmp(w->former, w->replacement)) {
        w->count = 0;
        return XR_XIR_OK;
    }
    if (rename_leaves_outside(w->request, &refusal->detail) ||
        xlsp_source_rename_uncertain(w->request, w->former, w->replacement, &refusal->detail)) {
        refusal->problem = unsafe_name;
        return XR_XIR_BAD_VALUE;
    }
    return rename_verify(w, refusal);
}
XR_FUNC XrXirStatus xlsp_source_rename_json(const XlspSourceRename *request, XrJsonValue **output, XlspSourceRefusal *refusal) {
    RenameWork w = {.request = request, .resources = request->context->resources};
    *refusal = (XlspSourceRefusal){0};
    XrXirStatus status = rename_decide(&w, refusal);
    if (status == XR_XIR_OK) {
        *output = rename_workspace_json(&w);
        if (!*output) status = XR_XIR_OUT_OF_MEMORY;
    }
    rename_free(&w);
    return status;
}
/* The end of a name belongs to it. */
static bool rename_under(XrLspRange range, XrLspPosition at) {
    return range.start.line == at.line && range.start.character <= at.character && at.character <= range.end.character;
}
XR_FUNC XrXirStatus xlsp_source_rename_prepare_json(const XlspSourceRename *request, XrLspPosition position,
    XrJsonValue **output) {
    RenameWork w = {.request = request, .resources = request->context->resources};
    XrXirStatus status = rename_collect(&w);
    const RenameEdit *selected = NULL;
    for (size_t i = 0; i < w.count && status == XR_XIR_OK && !selected; ++i)
        if (w.edits[i].document == request->corpus->entry && rename_under(w.edits[i].range, position)) selected = &w.edits[i];
    if (status == XR_XIR_OK && !selected) status = XR_XIR_UNRESOLVED;
    if (status == XR_XIR_OK) {
        XrJsonValue *result = xjson_new_object();
        if (result && index_json_member(result, "range", index_json_range(selected->range)) &&
            index_json_member(result, "placeholder", xjson_new_string(w.former))) *output = result;
        else {
            xjson_free(result);
            status = XR_XIR_OUT_OF_MEMORY;
        }
    }
    rename_free(&w);
    return status;
}
