/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_check.c - Compiles each open document and sorts its mistakes by file
 */
#include "xlsp_source_check.h"
#include "xlsp_index_json.h"
#include "xlsp_source_syntax.h"
#include "xlsp_source_workspace_internal.h"
#include "../../base/xchecks.h"
#include "../../base/xmalloc.h"
#include "../../types/xcompile_memory.h"
#include <limits.h>

typedef struct SourceCheckRun {
    XlspSourceWorkspace *workspace;
    const XlspSourceDocument *documents;
    size_t document_count;
    size_t *admitted;      // The document of each workspace entry
    bool *broken;          // The document has syntax mistakes, which hide all others
    bool *covered;         // A program that compiled contains the document
    XlspSourceCheck result;
} SourceCheckRun;

// ---------------------------------------------------------------------------
// Lists
// ---------------------------------------------------------------------------

XR_FUNC void xlsp_source_check_free(XlspSourceCheck *check) {
    if (!check) return;
    for (size_t i = 0; i < check->count; ++i) {
        xr_free(check->files[i].uri);
        xjson_free(check->files[i].list);
    }
    xr_free(check->files);
    xlsp_source_fixes_free(&check->fixes);
    *check = (XlspSourceCheck){0};
}
static XlspFileDiagnostics *check_add_file(XlspSourceCheck *check, const char *uri, size_t length) {
    if (check->count == check->capacity) {
        size_t capacity = check->capacity ? check->capacity * 2 : 8;
        XlspFileDiagnostics *files = xr_realloc(check->files, capacity * sizeof(*files));
        if (!files) return NULL;
        check->files = files;
        check->capacity = capacity;
    }
    XlspFileDiagnostics file = {.uri = xr_malloc(length + 1), .list = xjson_new_array()};
    if (!file.uri || !file.list) {
        xr_free(file.uri);
        xjson_free(file.list);
        return NULL;
    }
    memcpy(file.uri, uri, length);
    file.uri[length] = '\0';
    check->files[check->count] = file;
    return &check->files[check->count++];
}
/* Two programs that contain the same file find the same mistake in it. */
static bool check_list_has(const XrJsonValue *list, XrLspPosition start, const char *message) {
    for (int i = 0; i < list->as.array.count; ++i) {
        XrJsonValue *item = list->as.array.items[i];
        XrJsonValue *at = xjson_get(xjson_get(item, "range"), "start");
        if (xjson_get_int(at, "line") == (int)start.line && xjson_get_int(at, "character") == (int)start.character &&
            !strcmp(xjson_get_string(item, "message"), message)) return true;
    }
    return false;
}
static bool check_add_mistake(XrJsonValue *list, XrLspRange range, const char *message) {
    XrJsonValue *item = xlsp_source_mistake_json(range, message);
    if (item && xjson_array_push(list, item)) return true;
    xjson_free(item);
    return false;
}

// ---------------------------------------------------------------------------
// Files of a report
// ---------------------------------------------------------------------------

/* An open document is known by its path. */
static size_t check_document_of(const SourceCheckRun *run, const char *path) {
    const XlspSourceWorkspace *w = run->workspace;
    for (size_t i = 0; i < w->count; ++i)
        if (xlsp_source_path_equal(w->entries[i].binding->source_path, path)) return run->admitted[i];
    return run->document_count;
}
/* Any other file gets its own list. */
static XrXirStatus check_file_of(SourceCheckRun *run, const char *path, size_t entry, size_t *output) {
    *output = path ? check_document_of(run, path) : run->admitted[entry];
    if (*output < run->document_count) return XR_XIR_OK;
    char *uri = NULL;
    XrXirStatus status = xlsp_index_file_uri(run->workspace->context.resources, path, &uri);
    if (status != XR_XIR_OK) return status;
    size_t found = run->document_count;
    while (found < run->result.count && strcmp(run->result.files[found].uri, uri)) ++found;
    if (found == run->result.count && !check_add_file(&run->result, uri, strlen(uri))) status = XR_XIR_OUT_OF_MEMORY;
    xr_compile_resources_free(uri);
    *output = found;
    return status;
}
/* The report projected every place from the text that the compiler read. A
 * place without one is shown at the beginning of its line or of the file. */
static XrLspRange check_range(const XrFrontendLocation *at) {
    if (at->flags & XR_FRONTEND_LOCATION_UTF16)
        return (XrLspRange){{at->utf16_line, at->utf16_column}, {at->utf16_end_line, at->utf16_end_column}};
    uint32_t line = at->flags & XR_FRONTEND_LOCATION_LINE ? (uint32_t)at->line - 1 : 0;
    return (XrLspRange){{line, 0}, {line, 0}};
}
static XrXirStatus check_add_fix(SourceCheckRun *run, size_t file, const XrFrontendRoot *root) {
    const char *path = root->fix->location.path;
    const size_t document = path ? check_document_of(run, path) : file;
    const bool open = document < run->document_count;
    XlspSourceFix fix = {.uri = run->result.files[file].uri, .message = (char *)root->message, .range = check_range(&root->primary),
        .title = (char *)root->fix->title, .text = (char *)root->fix->text, .place = check_range(&root->fix->location), .open = open};
    char *uri = NULL;
    XrXirStatus status = XR_XIR_OK;
    if (open) {
        fix.target = run->result.files[document].uri;
        fix.version = run->result.files[document].version;
    } else status = xlsp_index_file_uri(run->workspace->context.resources, path, &uri);
    if (uri) fix.target = uri;
    if (status == XR_XIR_OK && !xlsp_source_fixes_add(&run->result.fixes, &fix)) status = XR_XIR_OUT_OF_MEMORY;
    xr_compile_resources_free(uri);
    return status;
}
static XrXirStatus check_add_report(SourceCheckRun *run, size_t entry, const XrXirSourceFailure *failure) {
    XrFrontendReportInfo info = {0};
    if (!xr_frontend_report_info(failure->report, &info) || !info.roots) return XR_XIR_BAD_STRUCTURE;
    for (uint32_t i = 0; i < info.roots; ++i) {
        XrFrontendRoot root = {0};
        size_t file = 0;
        if (!xr_frontend_report_root(failure->report, i, &root)) return XR_XIR_BAD_STRUCTURE;
        XrXirStatus status = check_file_of(run, root.primary.path, entry, &file);
        if (status != XR_XIR_OK) return status;
        /* The editor shows the recovered syntax mistakes of this text instead. */
        if (file < run->document_count && run->broken[file]) continue;
        XrJsonValue *list = run->result.files[file].list;
        const XrLspRange range = check_range(&root.primary);
        if (!list || check_list_has(list, range.start, root.message)) continue;
        if (!check_add_mistake(list, range, root.message)) return XR_XIR_OUT_OF_MEMORY;
        if (root.fix) status = check_add_fix(run, file, &root);
        if (status != XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}

// ---------------------------------------------------------------------------
// Documents
// ---------------------------------------------------------------------------

static void check_unfinished(SourceCheckRun *run, size_t document, XrXirStatus reason) {
    XlspFileDiagnostics *file = &run->result.files[document];
    if (!file->list) return;
    xjson_free(file->list);
    file->list = NULL;
    ++run->result.unfinished;
    run->result.reason = reason;
}
/* Cancellation and a passed deadline end the check, not one document. */
static bool check_must_stop(XrXirStatus status) {
    return status == XR_XIR_CANCELLED || status == XR_XIR_DEADLINE || status == XR_XIR_CLOCK_FAILURE;
}
static XrXirStatus check_syntax_fix(SourceCheckRun *run, size_t document, const XlspSyntaxSnapshot *syntax,
    const XlspSyntaxDiagnostic *mistake) {
    const XlspSourceLines *lines = xlsp_source_syntax_lines(syntax);
    const XrParseFix *fix = &mistake->fix;
    const XlspFileDiagnostics *file = &run->result.files[document];
    XlspSourceFix own = {.uri = file->uri, .message = (char *)mistake->message, .title = (char *)fix->title, .target = file->uri,
        .text = (char *)fix->text, .open = true, .version = file->version};
    XrXirStatus status = xlsp_source_lines_position(lines, mistake->line, mistake->column, &own.range.start);
    if (status == XR_XIR_OK) status = xlsp_source_lines_position(lines, mistake->end_line, mistake->end_column, &own.range.end);
    if (status == XR_XIR_OK) status = xlsp_source_lines_position(lines, fix->line, fix->column, &own.place.start);
    if (status == XR_XIR_OK)
        status = xlsp_source_lines_position(lines, fix->line, fix->column + (int)strlen(fix->former), &own.place.end);
    if (status == XR_XIR_OK && !xlsp_source_fixes_add(&run->result.fixes, &own)) status = XR_XIR_OUT_OF_MEMORY;
    return status;
}
static XrXirStatus check_syntax(SourceCheckRun *run, size_t document) {
    XlspSyntaxSnapshot *syntax = NULL;
    XrXirStatus status = xlsp_source_parse_status(
        xlsp_source_syntax_build(run->workspace->session, &run->documents[document], &syntax));
    if (status == XR_XIR_OK && xlsp_source_syntax_diagnostics(syntax)) {
        XrJsonValue *list = NULL;
        status = xlsp_source_syntax_diagnostics_json(syntax, &list);
        if (status == XR_XIR_OK) {
            xjson_free(run->result.files[document].list);
            run->result.files[document].list = list;
            run->broken[document] = true;
        }
        for (const XlspSyntaxDiagnostic *at = xlsp_source_syntax_diagnostics(syntax); at && status == XR_XIR_OK; at = at->next)
            if (at->fix.title[0]) status = check_syntax_fix(run, document, syntax, at);
    }
    xlsp_source_syntax_free(syntax);
    return status;
}
static XrXirStatus check_project(SourceCheckRun *run, size_t document) {
    /* No program takes a text with a NUL, whatever its project is. */
    if (memchr(run->documents[document].text, 0, run->documents[document].length)) return XR_XIR_OK;
    XrManifestDiagnostic manifest = {{0}};
    size_t entry = run->workspace->count;
    XrXirStatus status = xlsp_source_workspace_admit(run->workspace, &run->documents[document], &manifest);
    if (status == XR_XIR_OK) run->admitted[entry] = document;
    if (!xlsp_source_language_status(status)) return status;
    char message[sizeof(manifest.message) + 64];
    snprintf(message, sizeof(message), "the project of this file cannot be used: %s",
        manifest.message[0] ? manifest.message : "its manifest is not valid");
    return check_add_mistake(run->result.files[document].list, (XrLspRange){{0, 0}, {0, 0}}, message) ?
        XR_XIR_OK : XR_XIR_OUT_OF_MEMORY;
}
/* Remembers which documents the correct program contains. */
static void check_cover(SourceCheckRun *run, const XrXirSourceView *program) {
    for (size_t i = 0; program && i < run->workspace->count; ++i)
        for (uint32_t m = 0; m < program->module_count; ++m)
            if (xlsp_source_path_equal(run->workspace->entries[i].binding->source_path, program->modules[m].path))
                run->covered[run->admitted[i]] = true;
}
static XrXirStatus check_program(SourceCheckRun *run, size_t entry) {
    XrXirSourceResult checked = {0};
    XrXirSourceFailure failure = {0};
    XrXirStatus status = xlsp_source_workspace_check(run->workspace, entry, &checked, &failure);
    if (status == XR_XIR_OK) check_cover(run, xr_xir_compile_source_snapshot_view(checked.snapshot));
    else if (xlsp_source_language_status(status) && failure.report) status = check_add_report(run, entry, &failure);
    xr_xir_compile_source_result_free(&checked);
    xr_xir_compile_source_failure_free(&failure);
    return status;
}
typedef XrXirStatus (*SourceCheckStep)(SourceCheckRun *, size_t);
/* One document that hits a limit does not hide the mistakes of the others. */
static XrXirStatus check_step(SourceCheckRun *run, SourceCheckStep step, size_t argument, size_t document) {
    XrXirStatus status = step(run, argument);
    if (status == XR_XIR_OK || check_must_stop(status)) return status;
    check_unfinished(run, document, status);
    return XR_XIR_OK;
}
static XrXirStatus check_documents(SourceCheckRun *run) {
    XrXirStatus status = XR_XIR_OK;
    for (size_t i = 0; i < run->document_count && status == XR_XIR_OK; ++i) {
        status = check_step(run, check_syntax, i, i);
        if (status == XR_XIR_OK && run->result.files[i].list) status = check_step(run, check_project, i, i);
    }
    for (size_t i = 0; i < run->workspace->count && status == XR_XIR_OK; ++i) {
        size_t document = run->admitted[i];
        /* A text that cannot be parsed has no program to compile. */
        if (!run->broken[document] && !run->covered[document]) status = check_step(run, check_program, i, document);
    }
    return status;
}
static bool check_prepare(SourceCheckRun *run) {
    size_t count = run->document_count;
    run->admitted = xr_calloc(count, sizeof(*run->admitted));
    run->broken = xr_calloc(count, sizeof(*run->broken));
    run->covered = xr_calloc(count, sizeof(*run->covered));
    if (!run->admitted || !run->broken || !run->covered) return false;
    for (size_t i = 0; i < count; ++i) {
        XlspFileDiagnostics *file = check_add_file(&run->result, run->documents[i].uri, run->documents[i].uri_length);
        if (!file) return false;
        file->open = true;
        file->version = (int)run->documents[i].version;
    }
    return true;
}
XR_FUNC XrXirStatus xlsp_source_check_run(const XrXirCompileContext *context, const XlspSourceDocument *documents,
    size_t count, XrCompileRequestControl *control, XlspSourceCheck *output) {
    if (!documents || !count || !output || output->files) return XR_XIR_BAD_STRUCTURE;
    SourceCheckRun run = {.documents = documents, .document_count = count};
    XlspWorkspaceStage stage = XLSP_WORKSPACE_READY;
    XrXirStatus status = check_prepare(&run) ? XR_XIR_OK : XR_XIR_OUT_OF_MEMORY;
    if (status == XR_XIR_OK) status = xlsp_source_workspace_begin(context, count, control, &run.workspace, &stage);
    if (status == XR_XIR_OK) status = check_documents(&run);
    xlsp_source_workspace_free(run.workspace);
    xr_free(run.covered);
    xr_free(run.broken);
    xr_free(run.admitted);
    if (status == XR_XIR_OK) *output = run.result;
    else xlsp_source_check_free(&run.result);
    return status;
}
