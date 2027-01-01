/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_query.c - Capture and answer, by how much text an answer needs
 */
#include "xlsp_query.h"
#include "xlsp_source_bindings.h"
#include "xlsp_source_call_hierarchy.h"
#include "xlsp_source_completion.h"
#include "xlsp_source_config.h"
#include "xlsp_source_format.h"
#include "xlsp_source_lenses.h"
#include "xlsp_source_links.h"
#include "xlsp_source_on_type.h"
#include "xlsp_source_params.h"
#include "xlsp_source_references.h"
#include "xlsp_source_rename.h"
#include "xlsp_source_scope.h"
#include "xlsp_source_selection.h"
#include "xlsp_source_syntax.h"
#include "xlsp_source_type_hierarchy.h"
#include "xlsp_source_workspace_internal.h"
#include "xlsp_token_update.h"
#include "xlsp_workspace_symbols.h"
#include "../../api/xsource_compile.h"
#include "../../base/xchecks.h"
#include "../../types/xcompile_memory.h"
#include <stdio.h>
#include <string.h>

/* The texts that an answer is made from. */
typedef enum QueryReach {
    QUERY_ONE_TEXT,   // Only the named document
    QUERY_OPEN_TEXTS, // The program that starts at the document, and the open documents
    QUERY_PROJECTS,   // All programs with the document
    QUERY_NAMES       // The file index and the open documents
} QueryReach;
static QueryReach query_reach(XlspQueryKind kind) {
    switch (kind) {
    case XLSP_QUERY_FOLDING:
    case XLSP_QUERY_SELECTION:
    case XLSP_QUERY_DOCUMENT_SYMBOLS:
    case XLSP_QUERY_FORMATTING:
    case XLSP_QUERY_ON_TYPE: return QUERY_ONE_TEXT;
    case XLSP_QUERY_REFERENCES:
    case XLSP_QUERY_CALL_PREPARE:
    case XLSP_QUERY_CALL_INCOMING:
    case XLSP_QUERY_CALL_OUTGOING:
    case XLSP_QUERY_TYPE_PREPARE:
    case XLSP_QUERY_TYPE_SUPERTYPES:
    case XLSP_QUERY_TYPE_SUBTYPES:
    case XLSP_QUERY_CODE_LENS:
    case XLSP_QUERY_RENAME:
    case XLSP_QUERY_PREPARE_RENAME: return QUERY_PROJECTS;
    case XLSP_QUERY_WORKSPACE_SYMBOLS: return QUERY_NAMES;
    default: return QUERY_OPEN_TEXTS;
    }
}
/* The items of a hierarchy can lie in files that are not open. */
static bool query_names_open_document(XlspQueryKind kind) {
    return kind != XLSP_QUERY_WORKSPACE_SYMBOLS && kind != XLSP_QUERY_CALL_INCOMING &&
        kind != XLSP_QUERY_CALL_OUTGOING && kind != XLSP_QUERY_TYPE_SUPERTYPES && kind != XLSP_QUERY_TYPE_SUBTYPES;
}

struct XlspQuery {
    XrXirCompileContext context; // Holds a lease of the ledger
    XlspQueryKind kind;
    XlspSourceParams *json;      // The parameters as the client sent them
    XlspQueryParams params;      // Borrows json
    XlspOpenTexts *texts;
    size_t entry;                // The named document in the texts
    XlspConfig config;
    char *folders[MAX_WORKSPACE_FOLDERS];
    size_t folder_count;
    XlspSourceTokens *former_tokens; // Only when the client still has them
    uint32_t former_result_id;
    XlspWorkspaceSymbols *symbols;
    bool started;
};

// ---------------------------------------------------------------------------
// Capture
// ---------------------------------------------------------------------------

XR_FUNC void xlsp_query_free(XlspQuery *query) {
    if (!query) return;
    XrCompileResources *resources = query->context.resources;
    xlsp_workspace_symbols_free(query->symbols);
    xlsp_source_tokens_free(query->former_tokens);
    for (size_t i = 0; i < query->folder_count; ++i) xr_compile_resources_free(query->folders[i]);
    xlsp_source_config_copy_free(&query->config);
    xlsp_open_texts_free(query->texts);
    xlsp_source_params_free(query->json);
    xr_compile_resources_free(query);
    xr_compile_resources_release(resources);
}
static XrXirStatus query_copy_folders(XlspQuery *query, const XlspQueryInput *input) {
    XrCompileResources *resources = query->context.resources;
    XrXirStatus status = XR_XIR_OK;
    for (size_t i = 0; i < input->folder_count && status == XR_XIR_OK; ++i) {
        size_t size = strlen(input->folders[i].path) + 1;
        status = xir_compile_resource_status(xr_compile_resources_alloc(resources, size, (void **)&query->folders[i]));
        if (status != XR_XIR_OK) break;
        memcpy(query->folders[i], input->folders[i].path, size);
        ++query->folder_count;
    }
    return status;
}
/* An edit list is only possible against the tokens that the client names. */
static XrXirStatus query_copy_tokens(XlspQuery *query, const XlspQueryInput *input) {
    query->former_result_id = input->former_result_id;
    if (query->kind != XLSP_QUERY_SEMANTIC_DELTA || !input->former_tokens) return XR_XIR_OK;
    char id[16];
    int size = snprintf(id, sizeof(id), "%u", input->former_result_id);
    if (query->params.text_length != (size_t)size || memcmp(query->params.text, id, (size_t)size)) return XR_XIR_OK;
    return xlsp_source_tokens_clone(query->context.resources, input->former_tokens, &query->former_tokens);
}
static XlspQueryRefusal query_fill(XlspQuery *query, const XlspQueryInput *input) {
    XrXirStatus status = xir_compile_resource_status(
        xlsp_source_params_new(query->context.resources, input->params, &query->json));
    if (status == XR_XIR_BAD_STRUCTURE) return XLSP_QUERY_BAD_PARAMS;
    if (status != XR_XIR_OK) return XLSP_QUERY_NO_MEMORY;
    if (!xlsp_query_params_decode(query->kind, xlsp_source_params_view(query->json), &query->params))
        return XLSP_QUERY_BAD_PARAMS;
    if (query_names_open_document(query->kind) &&
        !xlsp_open_texts_find(*input->texts, query->params.uri, query->params.uri_length, &query->entry))
        return XLSP_QUERY_NOT_OPEN;
    bool projects = query_reach(query->kind) == QUERY_PROJECTS;
    if (projects || query->kind == XLSP_QUERY_FORMATTING || query->kind == XLSP_QUERY_INLAY)
        status = xlsp_source_config_copy(query->context.resources, input->config, &query->config);
    if (status == XR_XIR_OK) status = projects ? query_copy_folders(query, input) : query_copy_tokens(query, input);
    return status == XR_XIR_OK ? XLSP_QUERY_ACCEPTED : XLSP_QUERY_NO_MEMORY;
}
XR_FUNC XlspQueryRefusal xlsp_query_new(const XlspQueryInput *input, XlspQuery **output) {
    XR_DCHECK(input && input->context.resources && input->texts && *input->texts && output && !*output,
        "a query needs a ledger, the texts and an empty receiver");
    XR_DCHECK((unsigned)input->kind < XLSP_QUERY_COUNT && input->folder_count <= MAX_WORKSPACE_FOLDERS,
        "the query kind and the folders are known");
    if (!input->params) return XLSP_QUERY_BAD_PARAMS;
    XrCompileResources *resources = input->context.resources;
    XlspQuery *query = NULL;
    if (xr_compile_resources_retain(resources) != XR_COMPILE_RESOURCE_OK) return XLSP_QUERY_NO_MEMORY;
    if (xr_compile_resources_calloc(resources, 1, sizeof(*query), (void **)&query) != XR_COMPILE_RESOURCE_OK) {
        xr_compile_resources_release(resources);
        return XLSP_QUERY_NO_MEMORY;
    }
    query->context = input->context;
    query->kind = input->kind;
    XlspQueryRefusal refusal = query_fill(query, input);
    if (refusal != XLSP_QUERY_ACCEPTED) {
        xlsp_query_free(query);
        return refusal;
    }
    query->texts = *input->texts;
    *input->texts = NULL;
    *output = query;
    return XLSP_QUERY_ACCEPTED;
}
/* A query about one text does not copy the others. */
static XrXirStatus query_capture_texts(const XrLspServer *server, const XlspQueryInput *input, const XrLspDocument *named,
    XlspOpenTexts **texts) {
    if (query_reach(input->kind) != QUERY_ONE_TEXT || !named)
        return xlsp_open_texts_capture(input->context.resources, server->doc_table, texts);
    XlspSourceDocument document = xlsp_document_source(named);
    return xlsp_open_texts_copy(input->context.resources, &document, 1, texts);
}
XR_FUNC XlspQueryRefusal xlsp_query_capture(const XrLspServer *server, XlspQueryKind kind, const XrJsonValue *params,
    XlspQuery **output) {
    XlspQueryParams read = {0};
    if (!xlsp_query_params_decode(kind, params, &read)) return XLSP_QUERY_BAD_PARAMS;
    const XrLspDocument *named = read.uri ? xlsp_document_get(server, read.uri) : NULL;
    if (query_names_open_document(kind) && !named) return XLSP_QUERY_NOT_OPEN;
    XrCompileResourceLimits limits = xr_source_compile_default_resource_limits();
    XrCompileResources *resources = NULL;
    if (xr_compile_resources_new(&limits, &resources) != XR_COMPILE_RESOURCE_OK) return XLSP_QUERY_NO_MEMORY;
    XlspOpenTexts *texts = NULL;
    XlspQueryInput input = {.context = {resources, xr_xir_compile_default_limits()}, .kind = kind, .params = params,
        .texts = &texts, .config = &server->config, .folders = server->workspace_folders,
        .folder_count = (size_t)server->workspace_folder_count,
        .former_tokens = named ? named->source_tokens : NULL,
        .former_result_id = named ? named->sem_token_result_id : 0};
    XlspQuery *query = NULL;
    XlspQueryRefusal refusal = XLSP_QUERY_NO_MEMORY;
    if (query_capture_texts(server, &input, named, &texts) == XR_XIR_OK) refusal = xlsp_query_new(&input, &query);
    if (refusal == XLSP_QUERY_ACCEPTED && kind == XLSP_QUERY_WORKSPACE_SYMBOLS &&
        xlsp_workspace_symbols_capture(resources, server->source_index, server->doc_table, read.text, read.text_length,
            &query->symbols) != XR_XIR_OK) refusal = XLSP_QUERY_NO_MEMORY;
    if (refusal == XLSP_QUERY_ACCEPTED) *output = query;
    else xlsp_query_free(query);
    xlsp_open_texts_free(texts);
    xr_compile_resources_release(resources);
    return refusal;
}

// ---------------------------------------------------------------------------
// Answers
// ---------------------------------------------------------------------------

typedef struct QueryRun {
    const XlspQuery *query;
    const XlspSourceDocument *documents;
    size_t count;
    XrCompileRequestControl *control;
    char **homes;     // The files that declare the name in question, by URI
    size_t home_count;
    bool everything;  // It is declared outside of the project
    bool wider;       // One of these is new
    XlspSourceScope *next; // The programs to ask instead of the present ones
    XlspQueryResult result;
} QueryRun;

static XrXirStatus query_outline(QueryRun *run) {
    const XlspSourceDocument *document = &run->documents[run->query->entry];
    XrCompilerSession *session = NULL;
    XlspSyntaxSnapshot *syntax = NULL;
    XlspSourceOutline *outline = NULL;
    XrXirStatus status = xir_compile_resource_status(xr_compile_session_new(run->query->context.resources, &session));
    if (status == XR_XIR_OK && run->control)
        status = xir_compile_resource_status(xr_compile_session_bind_request(session, run->control));
    if (status == XR_XIR_OK) status = xlsp_source_parse_status(xlsp_source_syntax_build(session, document, &syntax));
    if (status == XR_XIR_OK && run->query->kind == XLSP_QUERY_FOLDING)
        status = xlsp_source_syntax_folding_json(syntax, &run->result.json);
    else {
        if (status == XR_XIR_OK) status = xlsp_source_syntax_outline(syntax, &outline);
        if (status == XR_XIR_OK) status = xlsp_source_outline_json(outline, &run->result.json);
    }
    xlsp_source_outline_free(outline);
    xlsp_source_syntax_free(syntax);
    xr_compile_session_free(session);
    return status;
}
/* The client knows the indentation of this editor; the rest is configuration. */
static XrXirStatus query_format(QueryRun *run) {
    const XlspQuery *query = run->query;
    const XlspConfig *config = &query->config;
    XrFmtConfig format = xfmt_default_config;
    format.indent_size = query->params.tab_size;
    format.use_tabs = query->params.insert_spaces ? 0 : 1;
    format.max_line_length = config->format_max_line_length;
    format.align_branch_arrows = config->format_align_branch_arrows;
    format.align_enum_values = config->format_align_enum_values;
    format.align_struct_fields = config->format_align_struct_fields;
    format.align_trailing_comments = config->format_align_trailing_comments;
    format.wrap_long_lines = config->format_wrap_long_lines;
    format.multiline_trailing_comma = config->format_multiline_trailing_comma;
    return xlsp_source_format_json(query->context.resources, &run->documents[query->entry], &format, &run->result.json,
        run->control);
}
static XrXirStatus query_read_text(QueryRun *run) {
    const XlspQuery *query = run->query;
    const XlspSourceDocument *document = &run->documents[query->entry];
    switch (query->kind) {
    case XLSP_QUERY_SELECTION:
        return xlsp_source_selection_json(query->context.resources, document->text, document->length,
            query->params.positions, &run->result.json);
    case XLSP_QUERY_FORMATTING: return query_format(run);
    case XLSP_QUERY_ON_TYPE: {
        XlspSourceOnTypeInput typed = {query->params.position, (uint32_t)query->params.tab_size,
            query->params.insert_spaces, query->params.trigger};
        return xlsp_source_on_type_json(query->context.resources, document, &typed, &run->result.json, run->control);
    }
    default: return query_outline(run);
    }
}
/* A reason that the user can act on, in contrast to a limit or the machine. */
static XrXirStatus query_refuse(QueryRun *run, XrXirStatus status, const char *problem) {
    run->result.problem = problem;
    run->result.refused = status == XR_XIR_IO || xlsp_source_language_status(status);
    return status;
}
/* An editor asks these questions on its own, at every edit or movement. While
 * the program cannot be read there is nothing to say; the diagnostics explain
 * why. Whoever looks for users of a name must learn that the search failed. */
static bool query_may_be_silent(XlspQueryKind kind) {
    return kind == XLSP_QUERY_DEFINITION || kind == XLSP_QUERY_HIGHLIGHTS || kind == XLSP_QUERY_HOVER ||
        kind == XLSP_QUERY_SIGNATURE || kind == XLSP_QUERY_CODE_LENS || kind == XLSP_QUERY_DOCUMENT_LINKS ||
        kind == XLSP_QUERY_COMPLETION || kind == XLSP_QUERY_INLAY;
}
static XrXirStatus query_nothing(QueryRun *run) {
    run->result.json = xjson_new_null();
    return run->result.json ? XR_XIR_OK : XR_XIR_OUT_OF_MEMORY;
}
static XrXirStatus query_unread(QueryRun *run, XrXirStatus status, const char *problem) {
    query_refuse(run, status, problem);
    return run->result.refused && query_may_be_silent(run->query->kind) ? query_nothing(run) : status;
}
/* Without the tree of a text there are no symbols, and nothing is formatted. */
static XrXirStatus query_one_text(QueryRun *run) {
    XrXirStatus status = query_read_text(run);
    return xlsp_source_language_status(status) ? query_nothing(run) : status;
}
static XrXirStatus query_links(QueryRun *run) {
    XlspSourceLinks *links = NULL;
    XrXirStatus status = xlsp_source_links_build(&run->query->context, run->documents, run->count, run->query->entry, &links);
    if (status == XR_XIR_OK) status = xlsp_source_links_json(links, &run->result.json);
    else status = query_unread(run, status, "the project of the file cannot be used");
    xlsp_source_links_free(links);
    return status;
}
static XrXirStatus query_tokens(QueryRun *run, XlspSourceWorkspace *workspace) {
    const XlspQuery *query = run->query;
    const XlspSourceDocument *document = &run->documents[query->entry];
    const XrLspRange *range = query->kind == XLSP_QUERY_SEMANTIC_RANGE ? &query->params.range : NULL;
    XlspSourceTokens *tokens = NULL;
    XrXirStatus status = xlsp_source_workspace_tokens(workspace, document->uri, document->uri_length, &tokens);
    if (status == XR_XIR_OK)
        status = xlsp_source_tokens_json(query->context.resources, tokens, query->former_tokens,
            range ? 0 : query->former_result_id + 1, query->kind == XLSP_QUERY_SEMANTIC_DELTA, range, &run->result.json);
    if (status == XR_XIR_OK && !range) {
        XlspTokenUpdateInput update = {query->context.resources, document->uri, document->uri_length,
            (int)document->version, query->former_result_id, &tokens};
        status = xlsp_token_update_new(&update, &run->result.token_update);
    }
    xlsp_source_tokens_free(tokens);
    return status;
}
static XrXirStatus query_navigate(QueryRun *run, XlspSourceWorkspace *workspace) {
    const XlspQuery *query = run->query;
    XrXirStatus status = xlsp_source_workspace_navigation(workspace, query->params.uri, query->params.uri_length,
        query->params.position, query->kind, &run->result.json);
    /* Most places of a text have no name, and some names stand for nothing. */
    return status == XR_XIR_UNRESOLVED || status == XR_XIR_UNSUPPORTED ? query_nothing(run) : status;
}
static XrXirStatus query_inlay(QueryRun *run, XlspSourceWorkspace *workspace) {
    const XlspQuery *query = run->query;
    const XlspSourceInlayRequest request = {query->params.uri, query->params.uri_length, query->params.range,
        query->config.inlay_types, query->config.inlay_parameters};
    return xlsp_source_workspace_inlay(workspace, &request, &run->result.json);
}
static XrXirStatus query_programs(QueryRun *run, const XlspSourceCorpus *corpus) {
    XlspSourceWorkspace *workspace = NULL;
    XlspWorkspaceStage stage = XLSP_WORKSPACE_READY;
    XrXirStatus status = xlsp_source_workspace_build(&run->query->context, corpus, &workspace, &stage, run->control);
    if (status != XR_XIR_OK) return query_unread(run, status, xlsp_workspace_stage_text(stage));
    const XlspQueryKind kind = run->query->kind;
    status = kind == XLSP_QUERY_INLAY ? query_inlay(run, workspace) :
        kind > XLSP_QUERY_SIGNATURE ? query_tokens(run, workspace) : query_navigate(run, workspace);
    xlsp_source_workspace_free(workspace);
    return status;
}
static XrXirStatus query_completion(QueryRun *run, const XlspSourceCorpus *corpus) {
    const XlspSourceCompletionRequest request = {&run->query->context, corpus, run->query->params.position, run->control};
    XlspWorkspaceStage stage = XLSP_WORKSPACE_READY;
    XrXirStatus status = xlsp_source_completion_json(&request, &run->result.json, &stage);
    return status == XR_XIR_OK ? status : query_unread(run, status, xlsp_workspace_stage_text(stage));
}
static XrXirStatus query_hierarchy(QueryRun *run, const XlspSourceCorpus *corpus, const XlspSourceBindings *bindings) {
    const XlspQuery *query = run->query;
    bool types = query->kind >= XLSP_QUERY_TYPE_PREPARE;
    XlspSourceHierarchyRequest request = {query->context.resources, corpus, bindings, xlsp_source_params_view(query->json),
        (unsigned)(query->kind - (types ? XLSP_QUERY_TYPE_PREPARE : XLSP_QUERY_CALL_PREPARE))};
    XrXirStatus status = types ? xlsp_source_type_hierarchy_json(&request, &run->result.json, run->control) :
        xlsp_source_call_hierarchy_json(&request, &run->result.json, run->control);
    return status == XR_XIR_OK ? status : query_refuse(run, status, "the file of this entry has changed");
}
static XrXirStatus query_add_home(QueryRun *run, const XlspSourceDocument *document) {
    for (size_t i = 0; i < run->home_count; ++i)
        if (strlen(run->homes[i]) == document->uri_length && !memcmp(run->homes[i], document->uri, document->uri_length))
            return XR_XIR_OK;
    XrCompileResources *resources = run->query->context.resources;
    XrXirStatus status = xir_compile_resource_status(
        xr_compile_resources_resize(resources, (void **)&run->homes, (run->home_count + 1) * sizeof(*run->homes)));
    char *uri = NULL;
    if (status == XR_XIR_OK)
        status = xir_compile_resource_status(xr_compile_resources_alloc(resources, document->uri_length + 1, (void **)&uri));
    if (status != XR_XIR_OK) return status;
    memcpy(uri, document->uri, document->uri_length);
    uri[document->uri_length] = '\0';
    run->homes[run->home_count++] = uri;
    run->wider = true;
    return XR_XIR_OK;
}
/* The homes were new, but most of them bring no other program. */
static bool query_same_programs(const XlspSourceCorpus *a, const XlspSourceCorpus *b) {
    if (a->count != b->count || a->program_count != b->program_count) return false;
    for (size_t i = 0; i < a->program_count; ++i) {
        const XlspSourceDocument *start = &a->documents[a->programs[i]];
        size_t at = 0;
        while (at < b->program_count && (b->documents[b->programs[at]].uri_length != start->uri_length ||
            memcmp(b->documents[b->programs[at]].uri, start->uri, start->uri_length))) ++at;
        if (at == b->program_count) return false;
    }
    return true;
}
static XrXirStatus query_capture(QueryRun *run, XlspSourceScope **output) {
    const XlspQuery *query = run->query;
    const XlspSourceScopeOptions options = {.context = &query->context, .documents = run->documents, .count = run->count,
        .uri = query->params.uri, .uri_length = query->params.uri_length, .homes = (const char *const *)run->homes,
        .home_count = run->home_count, .everything = run->everything, .folders = (const char *const *)query->folders,
        .folder_count = query->folder_count, .maximum_file_bytes = XLSP_SOURCE_MAXIMUM_FILE_BYTES,
        .configuration = &query->config, .control = run->control};
    XrXirStatus status = xlsp_source_scope_capture(&options, output);
    return status == XR_XIR_OK ? status : query_unread(run, status, "the files of the project cannot be read");
}
/* Who uses a name follows from the users of the files that declare it. When
 * these files bring more programs, they are the NEXT to be asked. */
static XrXirStatus query_homes(QueryRun *run, const XlspSourceCorpus *corpus, const XlspSourceBindings *bindings,
    const XlspSourceNames *names, const bool *asked) {
    XrXirStatus status = XR_XIR_OK;
    for (size_t p = 0; p < xlsp_source_bindings_count(bindings); ++p) {
        const XrXirTreeFactsView *view = xlsp_source_bindings_view(bindings, p);
        for (uint32_t i = 0; i < view->declaration_count && status == XR_XIR_OK; ++i) {
            if (!asked[xlsp_source_names_of(names, (XlspSourceNamed){p, i + 1})]) continue;
            const size_t at = xlsp_source_bindings_document(bindings, p, view->declarations[i].range.module);
            if (at == SIZE_MAX) {
                run->wider |= !run->everything;
                run->everything = true;
            } else if (at != corpus->entry) status = query_add_home(run, &corpus->documents[at]);
        }
    }
    if (!run->wider || status != XR_XIR_OK) return status;
    run->wider = false;
    status = query_capture(run, &run->next);
    if (status != XR_XIR_OK || !run->next) return status;
    const XlspSourceCorpus next = xlsp_source_scope_corpus(run->next);
    if (!query_same_programs(corpus, &next)) return XR_XIR_OK;
    xlsp_source_scope_free(run->next);
    run->next = NULL;
    return XR_XIR_OK;
}
static XrXirStatus query_rename(QueryRun *run, const XlspSourceCorpus *corpus, const XlspSourceBindings *bindings,
    const XlspSourceNames *names, XlspSourceNamed named) {
    const XlspQuery *query = run->query;
    const XlspSourceRename rename = {&query->context, corpus, bindings, names, named, query->params.text,
        query->params.text_length, run->control};
    if (query->kind == XLSP_QUERY_PREPARE_RENAME) {
        XrXirStatus status = xlsp_source_rename_prepare_json(&rename, query->params.position, &run->result.json);
        return xlsp_source_language_status(status) ? query_nothing(run) : status;
    }
    XlspSourceRefusal refusal;
    XrXirStatus status = xlsp_source_rename_json(&rename, &run->result.json, &refusal);
    run->result.detail = refusal.detail;
    return refusal.problem ? query_refuse(run, status, refusal.problem) : status;
}
/* The entries of ASKED are the names that matter to the question. */
static XrXirStatus query_one_name(QueryRun *run, const XlspSourceCorpus *corpus, const XlspSourceBindings *bindings,
    const XlspSourceNames *names, bool *asked) {
    const XlspQueryKind kind = run->query->kind;
    XlspSourceNamed named = {0};
    XrXirStatus status = xlsp_source_names_at(names, corpus->entry, run->query->params.position, &named);
    if (status == XR_XIR_OK && kind != XLSP_QUERY_REFERENCES && xlsp_source_names_document(names, named) == SIZE_MAX)
        status = XR_XIR_UNRESOLVED;
    if (xlsp_source_language_status(status))
        return kind == XLSP_QUERY_RENAME ? query_refuse(run, status, "no name of this project stands here") : query_nothing(run);
    if (status != XR_XIR_OK) return status;
    if (kind == XLSP_QUERY_REFERENCES) named = xlsp_source_names_target(names, named);
    const size_t name = xlsp_source_names_of(names, named);
    if (name == SIZE_MAX) return query_nothing(run);
    asked[name] = true;
    if (kind != XLSP_QUERY_PREPARE_RENAME) status = query_homes(run, corpus, bindings, names, asked);
    if (status != XR_XIR_OK || run->next || run->result.json) return status;
    if (kind != XLSP_QUERY_REFERENCES) return query_rename(run, corpus, bindings, names, named);
    return xlsp_source_references_json(run->query->context.resources, corpus, bindings, names, name,
        run->query->params.include_declaration, &run->result.json);
}
static XrXirStatus query_names(QueryRun *run, const XlspSourceCorpus *corpus, const XlspSourceBindings *bindings) {
    XrCompileResources *resources = run->query->context.resources;
    XlspSourceNames *names = NULL;
    bool *asked = NULL;
    XrXirStatus status = xlsp_source_names_build(resources, bindings, run->control, &names);
    if (status == XR_XIR_OK)
        status = xir_compile_resource_status(
            xr_compile_resources_calloc(resources, xlsp_source_names_count(names) + 1, sizeof(*asked), (void **)&asked));
    if (status == XR_XIR_OK && run->query->kind == XLSP_QUERY_CODE_LENS) {
        const XlspSourceLenses lenses = {resources, corpus, bindings, names, run->control};
        xlsp_source_lenses_names(&lenses, asked);
        status = query_homes(run, corpus, bindings, names, asked);
        if (status == XR_XIR_OK && !run->next && !run->result.json) status = xlsp_source_lenses_json(&lenses, &run->result.json);
    } else if (status == XR_XIR_OK) status = query_one_name(run, corpus, bindings, names, asked);
    xr_compile_resources_free(asked);
    xlsp_source_names_free(names);
    return status;
}
static XrXirStatus query_bindings(QueryRun *run, const XlspSourceCorpus *corpus) {
    const XlspQueryKind kind = run->query->kind;
    XlspSourceBindings *bindings = NULL;
    XrXirStatus status = xlsp_source_bindings_build(&run->query->context, corpus, &bindings, run->control);
    if (status != XR_XIR_OK) return query_unread(run, status, "the program cannot be read");
    status = kind >= XLSP_QUERY_CALL_PREPARE && kind <= XLSP_QUERY_TYPE_SUBTYPES ? query_hierarchy(run, corpus, bindings) :
        query_names(run, corpus, bindings);
    xlsp_source_bindings_free(bindings);
    return status;
}
static XrXirStatus query_projects(QueryRun *run) {
    XlspSourceScope *scope = NULL;
    XrXirStatus status = query_capture(run, &scope);
    while (scope && status == XR_XIR_OK) {
        const XlspSourceCorpus corpus = xlsp_source_scope_corpus(scope);
        status = query_bindings(run, &corpus);
        xlsp_source_scope_free(scope);
        scope = run->next;
        run->next = NULL;
    }
    xlsp_source_scope_free(scope);
    for (size_t i = 0; i < run->home_count; ++i) xr_compile_resources_free(run->homes[i]);
    xr_compile_resources_free(run->homes);
    return status;
}
static XrXirStatus query_open_texts(QueryRun *run) {
    if (run->query->kind == XLSP_QUERY_DOCUMENT_LINKS) return query_links(run);
    if (run->query->kind == XLSP_QUERY_INLAY && !run->query->config.inlay_types && !run->query->config.inlay_parameters)
        return query_nothing(run);
    size_t entry = run->query->entry;
    XlspSourceCorpus corpus = {.documents = run->documents, .count = run->count, .programs = &entry, .program_count = 1,
        .entry = entry};
    return run->query->kind == XLSP_QUERY_COMPLETION ? query_completion(run, &corpus) : query_programs(run, &corpus);
}
static XrXirStatus query_answer(QueryRun *run) {
    switch (query_reach(run->query->kind)) {
    case QUERY_ONE_TEXT: return query_one_text(run);
    case QUERY_OPEN_TEXTS: return query_open_texts(run);
    case QUERY_PROJECTS: return query_projects(run);
    case QUERY_NAMES: break;
    }
    return xlsp_workspace_symbols_json(run->query->symbols, run->query->texts, run->control, &run->result.json);
}
static bool query_cancelled(const void *context) {
    return atomic_load_explicit((const _Atomic bool *)context, memory_order_acquire);
}
XR_FUNC void xlsp_query_run(XlspQuery *query, const _Atomic bool *cancel, XlspQueryResult *output) {
    XR_DCHECK(query && !query->started && cancel && output && !output->json, "a query runs once into an empty result");
    query->started = true;
    XrCompileRequestControl control = {0};
    const XrCompileRequestOptions options = {.cancel_poll = query_cancelled, .cancel_context = (const void *)cancel,
        .deadline_mode = XR_COMPILE_DEADLINE_NONE};
    QueryRun run = {.query = query, .control = &control};
    run.documents = xlsp_open_texts_items(query->texts, &run.count);
    XrXirStatus status = xir_compile_resource_status(xr_compile_request_control_init(&options, &control));
    if (status == XR_XIR_OK) status = query_answer(&run);
    XlspQueryResult result = run.result;
    result.status = status;
    result.cancelled = query_cancelled((const void *)cancel) ||
        (control.initialized && control.status == XR_COMPILE_RESOURCE_CANCELLED);
    if (status != XR_XIR_OK && !result.problem) result.problem = "the query was not carried out";
    if (status == XR_XIR_OK && !result.json) {
        result.status = XR_XIR_BAD_STRUCTURE;
        result.problem = "the query has no result";
    }
    if (result.cancelled || result.status != XR_XIR_OK) {
        xjson_free(result.json);
        result.json = NULL;
        xlsp_token_update_free(result.token_update);
        result.token_update = NULL;
    }
    *output = result;
}
