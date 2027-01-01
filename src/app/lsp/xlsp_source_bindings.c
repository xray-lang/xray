/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_bindings.c - Own immutable canonical Source binding observations
 *
 * KEY CONCEPT:
 *   Canonical Source owns binding semantics. Consumers retain exact owned facts
 *   and reject unavailable evidence without publishing partial edits.
 */
#include "../../types/xcompile_memory.h"
#include "xlsp_source_bindings.h"
#include "xlsp_source_snapshot_internal.h"
#include "../../api/xsource_paths.h"
#include "../../api/xsource_authority.h"
#include "../../xir/xxir_source_corpus.h"
#include <string.h>

struct XlspSourceBindings {
    XrXirSourceSnapshot **snapshots; // Of each program
    size_t **documents;              // Of each program, for each of its modules
    size_t count;
    char **paths;                    // Of each document
    XlspSourceLines **lines;
    size_t document_count;
};
XR_FUNC void xlsp_source_bindings_free(XlspSourceBindings *owner) {
    if (!owner) return;
    for (size_t i = 0; i < owner->count; ++i) {
        if (owner->snapshots) xr_xir_compile_source_snapshot_free(owner->snapshots[i]);
        if (owner->documents) xr_compile_resources_free(owner->documents[i]);
    }
    for (size_t i = 0; i < owner->document_count; ++i) {
        if (owner->paths) xr_compile_resources_free(owner->paths[i]);
        if (owner->lines) xlsp_source_lines_free(owner->lines[i]);
    }
    xr_compile_resources_free(owner->snapshots);
    xr_compile_resources_free(owner->documents);
    xr_compile_resources_free(owner->paths);
    xr_compile_resources_free(owner->lines);
    xr_compile_resources_free(owner);
}
XR_FUNC size_t xlsp_source_bindings_count(const XlspSourceBindings *owner) {
    return owner ? owner->count : 0;
}
static XrXirSourceSnapshot *bindings_snapshot(const XlspSourceBindings *owner, size_t program) {
    return owner && program < owner->count ? owner->snapshots[program] : NULL;
}
XR_FUNC const XrXirSourceView *xlsp_source_bindings_view(const XlspSourceBindings *owner, size_t program) {
    return xr_xir_compile_source_snapshot_view(bindings_snapshot(owner, program));
}
XR_FUNC const XrXirSourceSyntaxView *xlsp_source_bindings_syntax(const XlspSourceBindings *owner, size_t program) {
    return xr_xir_compile_source_snapshot_syntax(bindings_snapshot(owner, program));
}
XR_FUNC const XrXirSourceCalls *xlsp_source_bindings_calls(const XlspSourceBindings *owner, size_t program) {
    return xr_xir_compile_source_snapshot_calls(bindings_snapshot(owner, program));
}
XR_FUNC const XrXirSourceTypeFacts *xlsp_source_bindings_types(const XlspSourceBindings *owner, size_t program) {
    return xr_xir_compile_source_snapshot_type_facts(bindings_snapshot(owner, program));
}
XR_FUNC const char *xlsp_source_bindings_path(const XlspSourceBindings *owner,size_t index){return owner&&index<owner->document_count?owner->paths[index]:NULL;}
XR_FUNC size_t xlsp_source_bindings_document(const XlspSourceBindings *owner, size_t program, uint32_t module) {
    const XrXirSourceView *view = xlsp_source_bindings_view(owner, program);
    return view && module < view->module_count ? owner->documents[program][module] : SIZE_MAX;
}
static const XlspSourceLines *bindings_lines(const XlspSourceBindings *owner,size_t index){return owner&&index<owner->document_count?owner->lines[index]:NULL;}
XR_FUNC XrXirStatus xlsp_source_bindings_range(const XlspSourceBindings *owner,size_t index,XrXirSourceRange range,XrLspRange *out) {
    const XlspSourceLines *lines=bindings_lines(owner,index);XrLspRange result;
    XrXirStatus status=xlsp_source_lines_position(lines,range.line,range.column,&result.start);
    if(status==XR_XIR_OK)status=xlsp_source_lines_position(lines,range.end_line,range.end_column,&result.end);
    if(status==XR_XIR_OK)*out=result;
    return status;
}
XR_FUNC XrXirStatus xlsp_source_bindings_offset(const XlspSourceBindings *owner,size_t index,XrXirSourceRange range,size_t *out) {
    return xlsp_source_lines_offset(bindings_lines(owner,index),range.line,range.column,out);
}
XR_FUNC XrXirStatus xlsp_source_bindings_cursor(const XlspSourceBindings *owner,size_t index,XrLspPosition position,XlspSourceCursor *out) {
    return xlsp_source_lines_name(bindings_lines(owner,index),position,out);
}
static XrXirStatus bindings_manifest(XrManifestStatus s) {
    return s==XR_MANIFEST_MEMORY_LIMIT?XR_XIR_MEMORY_LIMIT:s==XR_MANIFEST_OK?XR_XIR_OK:s==XR_MANIFEST_OVERFLOW?XR_XIR_BUDGET:s==XR_MANIFEST_OUT_OF_MEMORY?XR_XIR_OUT_OF_MEMORY:
        s==XR_MANIFEST_IO?XR_XIR_IO:s==XR_MANIFEST_NOT_FOUND?XR_XIR_UNRESOLVED:s==XR_MANIFEST_UNSUPPORTED?XR_XIR_UNSUPPORTED:XR_XIR_BAD_STRUCTURE;
}
static XrXirStatus bindings_path_copy(XrCompileResources *r,const char *text,char **out) {
    size_t length=0;for(;;++length){if(!text[length])break;if(length==SIZE_MAX-1)return XR_XIR_BUDGET;}
    XrXirStatus s=xir_compile_resource_status(xr_compile_resources_alloc(r,length+1,(void **)out));
    if(s==XR_XIR_OK)memcpy(*out,text,length+1);
    return s;
}
static XrXirStatus bindings_library_status(XrSourceCompileStatus status) {
    switch (status) {
    case XR_SOURCE_COMPILE_OK: return XR_XIR_OK;
    case XR_SOURCE_COMPILE_MEMORY_LIMIT: return XR_XIR_MEMORY_LIMIT;
    case XR_SOURCE_COMPILE_OVERFLOW: return XR_XIR_OVERFLOW;
    case XR_SOURCE_COMPILE_CANCELLED: return XR_XIR_CANCELLED;
    case XR_SOURCE_COMPILE_DEADLINE: return XR_XIR_DEADLINE;
    case XR_SOURCE_COMPILE_CLOCK_FAILURE: return XR_XIR_CLOCK_FAILURE;
    case XR_SOURCE_COMPILE_BUDGET: return XR_XIR_BUDGET;
    case XR_SOURCE_COMPILE_OUT_OF_MEMORY: return XR_XIR_OUT_OF_MEMORY;
    case XR_SOURCE_COMPILE_NOT_FOUND: return XR_XIR_UNRESOLVED;
    default: return XR_XIR_IO;
    }
}
/* What is only needed until the last program is compiled. */
typedef struct BindingsBuild {
    const XrXirCompileContext *context;
    const XlspSourceCorpus *corpus;
    XrSourceAuthority **authorities; // Of each document
    XrModuleOverlayInput *overlays;  // Where no program starts, and then the start of the program at hand
    size_t shared;
    XrStdlibPath library;
    XrCompilerSession *session;
} BindingsBuild;
static XrXirStatus bindings_array(XrCompileResources *resources, size_t count, size_t size, void *out) {
    return xir_compile_resource_status(xr_compile_resources_calloc(resources, count, size, out));
}
static XrXirStatus bindings_document(BindingsBuild *build, XlspSourceBindings *owner, size_t index) {
    const XlspSourceDocument *document = &build->corpus->documents[index];
    XrCompileResources *resources = build->context->resources;
    char *path = NULL;
    XrXirStatus status = xir_compile_resource_status(
        xlsp_source_lines_new(resources, document->text, document->length, &owner->lines[index]));
    if (status == XR_XIR_OK) status = xlsp_source_uri_path(resources, document->uri, document->uri_length, &path);
    if (status != XR_XIR_OK) return status;
    XrTomlParseLimits limits = xr_source_compile_default_manifest_limits();
    XrSourceEntryInput input = {XR_SOURCE_ENTRY_TEXT, path, document->text, document->length};
    status = bindings_manifest(
        xr_source_authority_open_input(build->context, &input, NULL, &limits, &build->authorities[index], NULL));
    xr_compile_resources_free(path);
    if (status != XR_XIR_OK) return status;
    const XrModuleOverlayInput *overlay = xr_source_authority_overlay(build->authorities[index]);
    if (!overlay) return XR_XIR_BAD_STRUCTURE;
    if (!xlsp_source_corpus_starts(build->corpus, index)) build->overlays[build->shared++] = *overlay;
    return bindings_path_copy(resources, xr_source_authority_source_path(build->authorities[index]), &owner->paths[index]);
}
static XrXirStatus bindings_program(BindingsBuild *build, size_t document, XrXirSourceSnapshot **output) {
    XrSourceAuthority *authority = build->authorities[document];
    const XrProject *project = xr_source_authority_project(authority);
    XrXirSourceRequest request = {build->session, xr_source_authority_source_path(authority),
        xr_source_authority_entry(authority), build->context, build->library.path, xr_source_authority_lockfile(authority),
        XR_XIR_PROGRAM, NULL, xr_xir_target_host()};
    build->overlays[build->shared] = *xr_source_authority_overlay(authority);
    XrXirSourceCorpusRequest corpus = {&request, build->overlays, build->shared + 1, project ? project->native_plan : NULL, NULL};
    return xr_xir_compile_source_query_corpus(&corpus, output, NULL);
}
static XrXirStatus bindings_match(BindingsBuild *build, XlspSourceBindings *owner, size_t program) {
    const XrXirSourceView *view = xlsp_source_bindings_view(owner, program);
    const size_t count = view->module_count ? view->module_count : 1;
    XrXirStatus status = bindings_array(build->context->resources, count, sizeof(size_t), &owner->documents[program]);
    for (uint32_t m = 0; m < view->module_count && status == XR_XIR_OK; ++m) {
        size_t at = 0;
        while (at < owner->document_count && !xlsp_source_path_equal(view->modules[m].path, owner->paths[at])) ++at;
        owner->documents[program][m] = at < owner->document_count ? at : SIZE_MAX;
    }
    return status;
}
static XrXirStatus bindings_fill(BindingsBuild *build, XlspSourceBindings *owner, XrCompileRequestControl *control) {
    const XlspSourceCorpus *corpus = build->corpus;
    XrCompileResources *resources = build->context->resources;
    XrXirStatus status = bindings_array(resources, owner->count, sizeof(*owner->snapshots), &owner->snapshots);
    if (status == XR_XIR_OK) status = bindings_array(resources, owner->count, sizeof(*owner->documents), &owner->documents);
    if (status == XR_XIR_OK) status = bindings_array(resources, corpus->count, sizeof(*owner->paths), &owner->paths);
    if (status == XR_XIR_OK) status = bindings_array(resources, corpus->count, sizeof(*owner->lines), &owner->lines);
    if (status == XR_XIR_OK) status = bindings_array(resources, corpus->count, sizeof(*build->authorities), &build->authorities);
    if (status == XR_XIR_OK) status = bindings_array(resources, corpus->count, sizeof(*build->overlays), &build->overlays);
    if (status == XR_XIR_OK) status = bindings_library_status(xr_source_stdlib_path(resources, &build->library, NULL));
    if (status == XR_XIR_OK) status = xir_compile_resource_status(xr_compile_session_new(resources, &build->session));
    if (status == XR_XIR_OK && control)
        status = xir_compile_resource_status(xr_compile_session_bind_request(build->session, control));
    for (size_t i = 0; i < corpus->count && status == XR_XIR_OK; ++i) {
        status = xir_compile_resource_status(xr_compile_session_poll(build->session));
        if (status == XR_XIR_OK) status = bindings_document(build, owner, i);
    }
    for (size_t i = 0; i < owner->count && status == XR_XIR_OK; ++i) {
        status = xir_compile_resource_status(xr_compile_session_poll(build->session));
        if (status == XR_XIR_OK) status = bindings_program(build, corpus->programs[i], &owner->snapshots[i]);
        if (status == XR_XIR_OK) status = bindings_match(build, owner, i);
    }
    return status;
}
XR_FUNC XrXirStatus xlsp_source_bindings_build(const XrXirCompileContext *context, const XlspSourceCorpus *corpus,
    XlspSourceBindings **output, XrCompileRequestControl *control) {
    if (!context || !context->resources || !corpus || !corpus->documents || !corpus->count || !corpus->programs ||
        !corpus->program_count || !output || *output) return XR_XIR_BAD_STRUCTURE;
    for (size_t i = 0; i < corpus->program_count; ++i) if (corpus->programs[i] >= corpus->count) return XR_XIR_BAD_STRUCTURE;
    BindingsBuild build = {.context = context, .corpus = corpus};
    XlspSourceBindings *owner = NULL;
    XrXirStatus status = bindings_array(context->resources, 1, sizeof(*owner), &owner);
    if (status != XR_XIR_OK) return status;
    owner->count = corpus->program_count;
    owner->document_count = corpus->count;
    status = bindings_fill(&build, owner, control);
    xr_compile_session_free(build.session);
    for (size_t i = 0; i < corpus->count && build.authorities; ++i) xr_source_authority_close(build.authorities[i]);
    xr_compile_resources_free(build.authorities);
    xr_compile_resources_free(build.overlays);
    xr_source_stdlib_path_free(&build.library);
    if (status == XR_XIR_OK) *output = owner;
    else xlsp_source_bindings_free(owner);
    return status;
}
