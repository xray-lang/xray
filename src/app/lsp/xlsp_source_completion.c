/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_completion.c - What can be written where the cursor stands
 */
#include "xlsp_source_completion.h"
#include "xlsp_index_json.h"
#include "xlsp_source_offers.h"
#include "xlsp_source_syntax.h"
#include "xlsp_source_workspace_internal.h"
#include "../../base/xchecks.h"
#include "../../frontend/parser/xparse.h"
#include "../../types/xcompile_memory.h"
#include <stdio.h>
#include <string.h>

// ---------------------------------------------------------------------------
// The text with a name that is in question
// ---------------------------------------------------------------------------

typedef struct CompletionText {
    XlspSourceDocument *documents; // Those of the request, one of them with the new text
    char *text;
    char wanted[32];
} CompletionText;

static bool completion_contains(const XlspSourceDocument *document, const char *name) {
    const size_t length = strlen(name);
    const char *at = document->text, *end = at + document->length;
    while ((size_t)(end - at) >= length && (at = memchr(at, name[0], (size_t)(end - at) - length + 1)) != NULL) {
        if (!memcmp(at, name, length)) return true;
        ++at;
    }
    return false;
}
static void completion_name(const XlspSourceCorpus *corpus, CompletionText *output) {
    bool taken = true;
    for (unsigned n = 0; taken; ++n) {
        snprintf(output->wanted, sizeof(output->wanted), "completion_%u", n);
        taken = false;
        for (size_t i = 0; i < corpus->count && !taken; ++i)
            taken = completion_contains(&corpus->documents[i], output->wanted);
    }
}
/* The word around the place, which is a number when it starts with a digit. */
static bool completion_word(const XlspSourceDocument *document, size_t place, size_t *start, size_t *end) {
    *start = *end = place;
    while (*start && xlsp_source_name_byte(document->text[*start - 1])) --*start;
    while (*end < document->length && xlsp_source_name_byte(document->text[*end])) ++*end;
    return *start == *end || document->text[*start] < '0' || document->text[*start] > '9';
}
static XrXirStatus completion_text(const XlspSourceCompletionRequest *request, CompletionText *output, bool *possible) {
    XrCompileResources *resources = request->context->resources;
    const XlspSourceCorpus *corpus = request->corpus;
    const XlspSourceDocument *document = &corpus->documents[corpus->entry];
    XlspSourceLines *lines = NULL;
    XlspSourceCursor cursor = {0};
    size_t start = 0, end = 0;
    XrXirStatus status = xir_compile_resource_status(
        xlsp_source_lines_new(resources, document->text, document->length, &lines));
    if (status == XR_XIR_OK) status = xlsp_source_lines_cursor(lines, request->position, &cursor);
    xlsp_source_lines_free(lines);
    if (status != XR_XIR_OK) return status;
    *possible = completion_word(document, cursor.offset, &start, &end);
    if (!*possible) return XR_XIR_OK;
    completion_name(corpus, output);
    const size_t name = strlen(output->wanted), length = document->length - (end - start) + name;
    status = xir_compile_resource_status(xr_compile_resources_alloc(resources, length + 1, (void **)&output->text));
    if (status == XR_XIR_OK)
        status = xir_compile_resource_status(xr_compile_resources_alloc(resources,
            corpus->count * sizeof(*output->documents), (void **)&output->documents));
    if (status != XR_XIR_OK) return status;
    memcpy(output->text, document->text, start);
    memcpy(output->text + start, output->wanted, name);
    memcpy(output->text + start + name, document->text + end, document->length - end);
    output->text[length] = '\0';
    memcpy(output->documents, corpus->documents, corpus->count * sizeof(*output->documents));
    output->documents[corpus->entry].text = output->text;
    output->documents[corpus->entry].length = length;
    return XR_XIR_OK;
}

// ---------------------------------------------------------------------------
// Keywords
// ---------------------------------------------------------------------------

/* These words are keywords only in front of such a text, or the parser refuses
 * them only when it has read on. A word without a text is a value or a type,
 * which the compiler offers, or declares what the compiler cannot build. */
static const XrParserWord completion_forms[] = {
#define VALUE(word) {word, NULL, false, false}
#define WORD(word, tail) {word, tail, false, false}
#define DECLARES(word, tail) {word, tail, false, true}
    VALUE("this"), VALUE("super"), VALUE("bool"), VALUE("rune"), VALUE("string"), VALUE("union"),
    DECLARES("class", " A {"), DECLARES("struct", " A {"), DECLARES("enum", " A {"), DECLARES("interface", " A {"),
    DECLARES("packed", " struct A {"), DECLARES("export", " const a"), DECLARES("import", " a"),
    DECLARES("extern", " \"C\""), DECLARES("open", " class"),
    WORD("const", " a"), WORD("new", " A("), {"init", "() {}", true, false}, WORD("throws", "("), WORD("align", "("),
    WORD("suspend", " fn"), WORD("suspend", ")"), WORD("main", " fn"), WORD("main", ")"), WORD("pinned", " fn"),
    WORD("pinned", ")"), WORD("background", ")"), WORD("isolated", ")"), WORD("alloc", ")"), WORD("skip", ")"),
    WORD("timeout", ": 1"), WORD("panics", ": \"E0001\""), WORD("Inspect", ")"), WORD("JSON", ")"), WORD("Eq", ")"),
    WORD("Ord", ")"), WORD("Hash", ")"), WORD("Clone", ")"), WORD("safe", " fn"), WORD("open", " a("),
    WORD("override", " a("), WORD("move", " a"), WORD("ref", " a"), WORD("copy", " a"), WORD("flex", " a"),
    WORD("all", " a"), WORD("any", " a"), WORD("anySuccess", " a"), WORD("from", " a"), WORD("from", " \"a"),
    WORD("to", " a"), WORD("closed", " a"), WORD("after", " 1"), WORD("entry", "("),
#define XR_PUBLIC_ATTRIBUTE(id, spelling, targets, arguments, category, phase, production, impact, stability) \
    WORD(spelling, " fn"), WORD(spelling, "("),
#include "../../frontend/parser/xattribute_registry.def"
#undef XR_PUBLIC_ATTRIBUTE
#undef VALUE
#undef WORD
#undef DECLARES
};
static const char *const completion_reserved[] = {
#define XR_KW(name, length, token) name,
#include "../../frontend/lexer/xkeywords.def"
#undef XR_KW
};
enum {
    COMPLETION_FORMS = sizeof(completion_forms) / sizeof(completion_forms[0]),
    COMPLETION_RESERVED = sizeof(completion_reserved) / sizeof(completion_reserved[0])
};

static size_t completion_words(XrParserWord words[COMPLETION_FORMS + COMPLETION_RESERVED]) {
    size_t count = 0;
    for (size_t i = 0; i < COMPLETION_RESERVED; ++i) {
        size_t form = 0;
        while (form < COMPLETION_FORMS && strcmp(completion_forms[form].word, completion_reserved[i])) ++form;
        if (form == COMPLETION_FORMS) words[count++] = (XrParserWord){completion_reserved[i], "", false, false};
    }
    for (size_t i = 0; i < COMPLETION_FORMS; ++i)
        if (completion_forms[i].tail) words[count++] = completion_forms[i];
    return count;
}
/* A word can have several forms, and one like `main` is also a name elsewhere. */
static bool completion_has(XrJsonValue *items, const char *label) {
    for (int i = 0; i < xjson_array_len(items); ++i)
        if (!strcmp(xjson_get_string(xjson_array_get(items, i), "label"), label)) return true;
    return false;
}
static XrXirStatus completion_keywords(XrCompilerSession *session, const CompletionText *text, XrJsonValue *items) {
    XrParserWord words[COMPLETION_FORMS + COMPLETION_RESERVED];
    bool fits[COMPLETION_FORMS + COMPLETION_RESERVED] = {false};
    const size_t count = completion_words(words);
    const XrParseStatus parsed = xr_compile_parse_fitting(session, text->text, text->wanted, words, count, fits);
    if (parsed != XR_PARSE_OK) return xlsp_source_parse_status(parsed);
    for (size_t i = 0; i < count; ++i) {
        const char *word = words[i].word;
        if (!fits[i] || completion_has(items, word)) continue;
        const XlspSourceItem item = {.label = word, .kind = XR_COMPLETION_KEYWORD, .order = XLSP_ITEM_KEYWORD};
        if (!xlsp_source_item_json(items, &item)) return XR_XIR_OUT_OF_MEMORY;
    }
    return XR_XIR_OK;
}

// ---------------------------------------------------------------------------
// The answer
// ---------------------------------------------------------------------------

static XrXirStatus completion_items(const XlspSourceCompletionRequest *request, const CompletionText *text,
    XrJsonValue *items, XlspWorkspaceStage *stage) {
    XlspSourceCorpus corpus = *request->corpus;
    XlspSourceWorkspace *workspace = NULL;
    corpus.documents = text->documents;
    corpus.wanted = text->wanted;
    XrXirStatus status = xlsp_source_workspace_build(request->context, &corpus, &workspace, stage, request->control);
    if (status != XR_XIR_OK) return status;
    status = xlsp_source_offers_json(workspace->snapshots[0], items);
    if (status == XR_XIR_OK) status = completion_keywords(workspace->session, text, items);
    xlsp_source_workspace_free(workspace);
    return status;
}
XR_FUNC XrXirStatus xlsp_source_completion_json(const XlspSourceCompletionRequest *request, XrJsonValue **output,
    XlspWorkspaceStage *stage) {
    XR_DCHECK(request && request->corpus && request->corpus->program_count == 1 && output && !*output && stage,
        "a completion needs one program and an empty receiver");
    CompletionText text = {0};
    bool possible = false;
    XrJsonValue *items = xjson_new_array();
    *stage = XLSP_WORKSPACE_READY;
    XrXirStatus status = items ? completion_text(request, &text, &possible) : XR_XIR_OUT_OF_MEMORY;
    if (status == XR_XIR_OK && possible) status = completion_items(request, &text, items, stage);
    xr_compile_resources_free(text.documents);
    xr_compile_resources_free(text.text);
    if (status == XR_XIR_OK) *output = items;
    else xjson_free(items);
    return status;
}
