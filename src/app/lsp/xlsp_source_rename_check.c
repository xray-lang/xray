/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_rename_check.c - Decide whether a name can be changed safely
 *
 * KEY CONCEPT:
 *   The edits leave the shape of every program as it was. So the facts about
 *   the edited program must be the former ones row by row, whatever mistakes
 *   the program has, and its mistakes must stand on the same lines.
 */
#include "xlsp_source_rename.h"
#include "xlsp_source_check.h"
#include "xlsp_source_snapshot_internal.h"
#include "../../types/xcompile_memory.h"
#include <stdio.h>
#include <string.h>

// ---------------------------------------------------------------------------
// Names without a certain meaning
// ---------------------------------------------------------------------------

/* The first place of the word in a part of a text, comments and strings
 * included: nothing says what the tokens of this part are. */
static const char *rename_word(const char *text, size_t start, size_t end, const char *word) {
    const size_t length = strlen(word);
    for (size_t at = start; length <= end - at; ++at) {
        if (memcmp(text + at, word, length)) continue;
        if (at > start && xlsp_source_name_byte(text[at - 1])) continue;
        if (at + length < end && xlsp_source_name_byte(text[at + length])) continue;
        return text + at;
    }
    return NULL;
}
static void rename_say(XlspSourceDetail *detail, const char *path, int line, const char *name, const char *words) {
    char text[256];
    snprintf(text, sizeof(text), "`%.80s` %s", name, words);
    xlsp_source_detail_set(detail, path, line, text);
}
static bool rename_unread(const XlspSourceRename *request, size_t program, XrXirSourceRange part, const char *const names[2],
    XlspSourceDetail *detail) {
    const XlspSourceBindings *bindings = request->bindings;
    const size_t document = xlsp_source_bindings_document(bindings, program, part.module);
    size_t start = 0, end = 0;
    if (document == SIZE_MAX) return false;
    const XlspSourceDocument *text = &request->corpus->documents[document];
    XrXirSourceRange last = part;
    last.line = part.end_line;
    last.column = part.end_column;
    if (xlsp_source_bindings_offset(bindings, document, part, &start) != XR_XIR_OK) start = 0;
    if (xlsp_source_bindings_offset(bindings, document, last, &end) != XR_XIR_OK) end = text->length;
    for (int n = 0; n < 2; ++n) {
        const char *found = rename_word(text->text, start, end, names[n]);
        if (!found) continue;
        int line = part.line;
        for (const char *at = text->text + start; at < found; ++at) line += *at == '\n';
        rename_say(detail, xlsp_source_bindings_path(bindings, document), line, names[n], "stands in a part that has a mistake");
        return true;
    }
    return false;
}
XR_FUNC bool xlsp_source_rename_uncertain(const XlspSourceRename *request, const char *former, const char *replacement,
    XlspSourceDetail *detail) {
    const char *const names[2] = {former, replacement};
    for (size_t p = 0; p < xlsp_source_bindings_count(request->bindings); ++p) {
        const XrXirSourceTypeFacts *facts = xlsp_source_bindings_types(request->bindings, p);
        for (uint32_t i = 0; i < facts->unread_count; ++i)
            if (rename_unread(request, p, facts->unread[i], names, detail)) return true;
        for (uint32_t i = 0; i < facts->unresolved_count; ++i) {
            const XrXirSourceUnresolved *row = &facts->unresolved[i];
            const size_t document = xlsp_source_bindings_document(request->bindings, p, row->range.module);
            if (document == SIZE_MAX || (strcmp(row->name, former) && strcmp(row->name, replacement))) continue;
            rename_say(detail, xlsp_source_bindings_path(request->bindings, document), row->range.line, row->name,
                "has no known meaning here");
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// The same meaning
// ---------------------------------------------------------------------------

static bool rename_text_same(const char *a, const char *b) {
    return a && b ? !strcmp(a, b) : a == b;
}
/* The variable of `{code}` has the field as its target, and that of `{code: x}`
 * has none, while the reference to the field stands there in both. */
static bool rename_declaration_same(const XrXirTreeFactsDeclaration *a, const XrXirTreeFactsDeclaration *b) {
    return a->kind == b->kind && a->parent == b->parent && (a->target == b->target || a->kind == XR_XIR_SOURCE_BINDING) &&
        a->range.module == b->range.module && a->range.line == b->range.line && a->native_identity == b->native_identity;
}
static bool rename_reference_same(const XrXirSourceReference *a, const XrXirSourceReference *b) {
    return a->declaration == b->declaration && a->target == b->target && a->access == b->access &&
        a->range.module == b->range.module && a->range.line == b->range.line && rename_text_same(a->member, b->member);
}
/* One program before and after the edits. */
typedef struct RenamePair {
    const XlspSourceRename *request;
    size_t program, name;
    const XrXirTreeFactsView *before, *after;
    const XrXirSourceTypeFacts *known, *left; // The unresolved names of the two
    XlspSourceDetail *detail;
} RenamePair;

static bool rename_changes(const RenamePair *w, uint32_t declaration) {
    return xlsp_source_names_of(w->request->names, (XlspSourceNamed){w->program, declaration}) == w->name;
}
static bool rename_declarations_same(const RenamePair *w) {
    bool same = w->before->declaration_count == w->after->declaration_count;
    for (uint32_t i = 0; same && i < w->before->declaration_count; ++i) {
        const XrXirTreeFactsDeclaration *a = &w->before->declarations[i], *b = &w->after->declarations[i];
        same = rename_declaration_same(a, b) && (rename_changes(w, i + 1) || rename_text_same(a->name, b->name));
    }
    return same;
}
static bool rename_references_same(const RenamePair *w) {
    bool same = w->before->reference_count == w->after->reference_count;
    for (uint32_t i = 0; same && i < w->before->reference_count; ++i)
        same = rename_reference_same(&w->before->references[i], &w->after->references[i]);
    return same;
}
static bool rename_unresolved_same(const RenamePair *w) {
    bool same = w->known->unresolved_count == w->left->unresolved_count;
    for (uint32_t i = 0; same && i < w->known->unresolved_count; ++i)
        same = w->known->unresolved[i].range.line == w->left->unresolved[i].range.line &&
            rename_text_same(w->known->unresolved[i].name, w->left->unresolved[i].name);
    return same;
}
static void rename_say_here(const RenamePair *w, XrXirSourceRange at, const char *name, const char *words) {
    if (name && at.line > 0) rename_say(w->detail, w->before->modules[at.module].path, at.line, name, words);
}
/* Numbers of declarations and modules can have shifted by now. */
static bool rename_same_meaning(const RenamePair *w, uint32_t before, uint32_t after) {
    const XrXirTreeFactsDeclaration *a = &w->before->declarations[before - 1], *b = &w->after->declarations[after - 1];
    return a->kind == b->kind && a->range.line == b->range.line && a->native_identity == b->native_identity &&
        (rename_changes(w, before) || rename_text_same(a->name, b->name)) &&
        rename_text_same(w->before->modules[a->range.module].identity, w->after->modules[b->range.module].identity);
}
static const XrXirSourceReference *rename_next(const XrXirTreeFactsView *view, uint32_t module, uint32_t *at) {
    while (*at < view->reference_count && view->references[*at].range.module != module) ++*at;
    return *at < view->reference_count ? &view->references[(*at)++] : NULL;
}
/* The rows of one file keep their order, and so the first one that has no
 * partner is where the meaning changes. */
static bool rename_explain_references(const RenamePair *w, uint32_t module, uint32_t other) {
    static const char words[] = "would mean something else here";
    uint32_t i = 0, j = 0;
    for (;;) {
        const XrXirSourceReference *a = rename_next(w->before, module, &i), *b = rename_next(w->after, other, &j);
        if (!a && !b) return false;
        const uint32_t means = a ? xlsp_source_named(w->before, a) : 0, comes = b ? xlsp_source_named(w->after, b) : 0;
        if (a && b && a->range.line == b->range.line && rename_text_same(a->member, b->member) &&
            rename_same_meaning(w, means, comes)) continue;
        if (a) rename_say_here(w, a->range, w->before->declarations[means - 1].name, words);
        else rename_say_here(w, (XrXirSourceRange){.module = module, .line = b->range.line},
            w->after->declarations[comes - 1].name, words);
        return true;
    }
}
static void rename_explain(const RenamePair *w, const XlspSourceBindings *edited) {
    for (uint32_t i = 0; i < w->left->unresolved_count; ++i) {
        const XrXirSourceUnresolved *row = &w->left->unresolved[i];
        const size_t document = xlsp_source_bindings_document(edited, w->program, row->range.module);
        if (document == SIZE_MAX || (i < w->known->unresolved_count && w->known->unresolved[i].range.line == row->range.line &&
            rename_text_same(w->known->unresolved[i].name, row->name))) continue;
        rename_say(w->detail, xlsp_source_bindings_path(edited, document), row->range.line, row->name,
            "would have no meaning here");
        return;
    }
    for (uint32_t m = 0; m < w->before->module_count; ++m) {
        const size_t document = xlsp_source_bindings_document(w->request->bindings, w->program, m);
        for (uint32_t n = 0; document != SIZE_MAX && n < w->after->module_count; ++n)
            if (xlsp_source_bindings_document(edited, w->program, n) == document && rename_explain_references(w, m, n)) return;
    }
}
XR_FUNC bool xlsp_source_rename_confuses(const XlspSourceRename *request, const XlspSourceBindings *edited,
    XlspSourceDetail *detail) {
    for (size_t p = 0; p < xlsp_source_bindings_count(request->bindings); ++p) {
        const RenamePair pair = {request, p, xlsp_source_names_of(request->names, request->named),
            xlsp_source_bindings_view(request->bindings, p), xlsp_source_bindings_view(edited, p),
            xlsp_source_bindings_types(request->bindings, p), xlsp_source_bindings_types(edited, p), detail};
        if (pair.before->module_count == pair.after->module_count && rename_declarations_same(&pair) &&
            rename_references_same(&pair) && rename_unresolved_same(&pair)) continue;
        rename_explain(&pair, edited);
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// New mistakes
// ---------------------------------------------------------------------------

static int rename_mistake_line(XrJsonValue *item) {
    return (int)xjson_get_int(xjson_get(xjson_get(item, "range"), "start"), "line");
}
/* How many of the first mistakes of the list stand on the line. */
static int rename_mistakes_on(const XrJsonValue *list, int count, int line) {
    int found = 0;
    for (int i = 0; i < count; ++i) found += rename_mistake_line(list->as.array.items[i]) == line;
    return found;
}
static const XrJsonValue *rename_mistakes_of(const XlspSourceCheck *check, const char *uri) {
    for (size_t i = 0; i < check->count; ++i) if (!strcmp(check->files[i].uri, uri)) return check->files[i].list;
    return NULL;
}
static size_t rename_mistakes(const XlspSourceCheck *check) {
    size_t count = 0;
    for (size_t i = 0; i < check->count; ++i) if (check->files[i].list) count += (size_t)check->files[i].list->as.array.count;
    return count;
}
/* The messages can name the changed name, so that the lines are compared. */
static bool rename_file_broken(const XlspFileDiagnostics *file, const XrJsonValue *former, const char *path,
    XlspSourceDetail *detail) {
    for (int i = 0; file->list && i < file->list->as.array.count; ++i) {
        XrJsonValue *item = file->list->as.array.items[i];
        const int line = rename_mistake_line(item);
        const int allowed = former ? rename_mistakes_on(former, former->as.array.count, line) : 0;
        if (rename_mistakes_on(file->list, i + 1, line) <= allowed) continue;
        xlsp_source_detail_set(detail, path, line + 1, xjson_get_string(item, "message"));
        return true;
    }
    return false;
}
static XrXirStatus rename_check(const XlspSourceRename *request, const XlspSourceCorpus *corpus, XlspSourceCheck *check) {
    XrXirStatus status = xlsp_source_check_run(request->context, corpus->documents, corpus->count, request->control, check);
    return status == XR_XIR_OK && check->unfinished ? check->reason : status;
}
XR_FUNC XrXirStatus xlsp_source_rename_breaks(const XlspSourceRename *request, const XlspSourceCorpus *edited, bool *breaks,
    XlspSourceDetail *detail) {
    XlspSourceCheck after = {0}, before = {0};
    *breaks = false;
    XrXirStatus status = rename_check(request, edited, &after);
    if (status == XR_XIR_OK && rename_mistakes(&after)) status = rename_check(request, request->corpus, &before);
    for (size_t i = 0; i < after.count && status == XR_XIR_OK && !*breaks; ++i) {
        const XlspFileDiagnostics *file = &after.files[i];
        const char *path = i < edited->count ? xlsp_source_bindings_path(request->bindings, i) : file->uri;
        *breaks = rename_file_broken(file, rename_mistakes_of(&before, file->uri), path, detail);
    }
    xlsp_source_check_free(&after);
    xlsp_source_check_free(&before);
    return status;
}
