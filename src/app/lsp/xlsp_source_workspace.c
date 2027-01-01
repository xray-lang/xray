/* Copyright (c) 2026 Xinglei Xu. MIT License. */
#include "xlsp_source_workspace_internal.h"
#include "../../xir/xxir_source_corpus.h"
#include "xlsp_source_signature.h"
#include "xlsp_source_inlay.h"
#include "../../types/xcompile_memory.h"
#include <string.h>
#include <limits.h>
void xlsp_source_workspace_free(XlspSourceWorkspace *w) {
    if(!w)return;
    for(size_t i=0;i<w->compiled;++i)xlsp_source_snapshot_free(w->snapshots[i]);
    for(size_t i=0;i<w->count;++i)xr_source_authority_close(w->authorities[i]);
    xr_compile_resources_free(w->snapshots);xr_compile_resources_free(w->entries);
    xr_compile_resources_free(w->authorities);
    xr_compile_session_free(w->session);
    xr_source_stdlib_path_free(&w->stdlib);
    xr_compile_resources_free(w);
}
static XrXirStatus workspace_stdlib_status(XrSourceCompileStatus selected) {
    switch(selected) {
    case XR_SOURCE_COMPILE_OK: return XR_XIR_OK;
    case XR_SOURCE_COMPILE_BUDGET: return XR_XIR_BUDGET;
    case XR_SOURCE_COMPILE_MEMORY_LIMIT: return XR_XIR_MEMORY_LIMIT;
    case XR_SOURCE_COMPILE_OVERFLOW: return XR_XIR_OVERFLOW;
    case XR_SOURCE_COMPILE_CANCELLED: return XR_XIR_CANCELLED;
    case XR_SOURCE_COMPILE_DEADLINE: return XR_XIR_DEADLINE;
    case XR_SOURCE_COMPILE_CLOCK_FAILURE: return XR_XIR_CLOCK_FAILURE;
    case XR_SOURCE_COMPILE_OUT_OF_MEMORY: return XR_XIR_OUT_OF_MEMORY;
    case XR_SOURCE_COMPILE_NOT_FOUND: return XR_XIR_UNRESOLVED;
    default: return XR_XIR_IO;
    }
}
static XrXirStatus workspace_manifest_status(XrManifestStatus admitted) {
    switch(admitted) {
    case XR_MANIFEST_OK: return XR_XIR_OK;
    case XR_MANIFEST_MEMORY_LIMIT: return XR_XIR_MEMORY_LIMIT;
    case XR_MANIFEST_OVERFLOW: return XR_XIR_OVERFLOW;
    case XR_MANIFEST_OUT_OF_MEMORY: return XR_XIR_OUT_OF_MEMORY;
    case XR_MANIFEST_IO: return XR_XIR_IO;
    default: return XR_XIR_BAD_STRUCTURE;
    }
}
XR_FUNC XrXirStatus xlsp_source_workspace_begin(const XrXirCompileContext *context,size_t capacity,
    XrCompileRequestControl *control,XlspSourceWorkspace **output,XlspWorkspaceStage *stage) {
    if((control&&!control->initialized)||!context||!context->resources||!capacity||!output||*output||
        capacity>SIZE_MAX/sizeof(XlspSourceAdmittedDocument))return XR_XIR_BAD_STRUCTURE;
    XrCompileResources *resources=context->resources;
    XlspSourceWorkspace *w=NULL;XrXirStatus status=XR_XIR_OK;
    *stage=XLSP_WORKSPACE_ALLOCATION;
    if(control)status=xir_compile_resource_status(xr_compile_request_control_poll(control));
    if(status==XR_XIR_OK)status=xir_compile_resource_status(xr_compile_resources_calloc(resources,1,sizeof(*w),(void **)&w));
    if(status!=XR_XIR_OK)return status;
    w->context=*context;w->capacity=capacity;
    status=xir_compile_resource_status(xr_compile_resources_calloc(resources,capacity,sizeof(*w->authorities),(void **)&w->authorities));
    if(status==XR_XIR_OK)status=xir_compile_resource_status(xr_compile_resources_calloc(resources,capacity,sizeof(*w->entries),(void **)&w->entries));
    if(status==XR_XIR_OK)status=xir_compile_resource_status(xr_compile_resources_calloc(resources,capacity,sizeof(*w->snapshots),(void **)&w->snapshots));
    if(status==XR_XIR_OK) {
        *stage=XLSP_WORKSPACE_STDLIB;
        status=workspace_stdlib_status(xr_source_stdlib_path(resources,&w->stdlib,NULL));
    }
    if(status==XR_XIR_OK) {
        *stage=XLSP_WORKSPACE_SESSION;
        status=xir_compile_resource_status(xr_compile_session_new(resources,&w->session));
    }
    if(status==XR_XIR_OK&&control)status=xir_compile_resource_status(xr_compile_session_bind_request(w->session,control));
    if(status!=XR_XIR_OK){xlsp_source_workspace_free(w);return status;}
    *output=w;return XR_XIR_OK;
}
XR_FUNC XrXirStatus xlsp_source_workspace_admit(XlspSourceWorkspace *w,const XlspSourceDocument *document,
    XrManifestDiagnostic *diagnostic) {
    if(!w||!document||w->count>=w->capacity)return XR_XIR_BAD_STRUCTURE;
    char *path=NULL;
    XrXirStatus status=xir_compile_resource_status(xr_compile_session_poll(w->session));
    if(status==XR_XIR_OK)status=xlsp_source_uri_path(w->context.resources,document->uri,document->uri_length,&path);
    if(status!=XR_XIR_OK)return status;
    XrTomlParseLimits limits=xr_source_compile_default_manifest_limits();
    XrSourceEntryInput input={XR_SOURCE_ENTRY_TEXT,path,document->text,document->length};
    XrSourceAuthorityDiagnostics diagnostics={.manifest=diagnostic};
    XrSourceAuthority *authority=NULL;
    status=workspace_manifest_status(xr_source_authority_open_input(&w->context,&input,NULL,&limits,&authority,
        diagnostic?&diagnostics:NULL));
    xr_compile_resources_free(path);
    if(status!=XR_XIR_OK)return status;
    const XrModuleOverlayInput *binding=xr_source_authority_overlay(authority);
    if(!binding){xr_source_authority_close(authority);return XR_XIR_BAD_STRUCTURE;}
    const XrProject *project=xr_source_authority_project(authority);
    w->authorities[w->count]=authority;
    w->entries[w->count++]=(XlspSourceAdmittedDocument){document,binding,project?project->native_plan:NULL};
    return XR_XIR_OK;
}
static XrXirSourceRequest workspace_request(const XlspSourceWorkspace *w,size_t entry) {
    const XrModuleOverlayInput *binding=w->entries[entry].binding;
    return (XrXirSourceRequest){w->session,binding->source_path,&binding->authority,&w->context,w->stdlib.path,
        xr_source_authority_lockfile(w->authorities[entry]),XR_XIR_PROGRAM,NULL,xr_xir_target_host()};
}
XR_FUNC XrXirStatus xlsp_source_workspace_compile(XlspSourceWorkspace *w,size_t entry,XlspSourceSnapshot **output) {
    if(!w||entry>=w->count)return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status=xir_compile_resource_status(xr_compile_session_poll(w->session));
    if(status!=XR_XIR_OK)return status;
    const XrXirSourceRequest request=workspace_request(w,entry);
    return xlsp_source_snapshot_build(&request,w->entries,w->count,entry,w->wanted,output);
}
XR_FUNC XrXirStatus xlsp_source_workspace_check(XlspSourceWorkspace *w,size_t entry,XrXirSourceResult *output,
    XrXirSourceFailure *failure) {
    if(!w||entry>=w->count||!output)return XR_XIR_BAD_STRUCTURE;
    XrModuleOverlayInput *texts=NULL;
    XrXirStatus status=xir_compile_resource_status(xr_compile_session_poll(w->session));
    if(status==XR_XIR_OK)status=xir_compile_resource_status(
        xr_compile_resources_calloc(w->context.resources,w->count,sizeof(*texts),(void **)&texts));
    if(status!=XR_XIR_OK)return status;
    for(size_t i=0;i<w->count;++i)texts[i]=*w->entries[i].binding;
    const XrXirSourceRequest request=workspace_request(w,entry);
    const XrXirSourceCorpusRequest corpus={.entry=&request,.overlays=texts,.overlay_count=w->count,
        .native_package=w->entries[entry].native_package};
    status=xr_xir_compile_source_check_corpus(&corpus,output,NULL,failure);
    xr_compile_resources_free(texts);
    return status;
}
static XrXirStatus workspace_admit_shared(XlspSourceWorkspace *w,const XlspSourceCorpus *corpus) {
    for(size_t i=0;i<corpus->count;++i) {
        if(xlsp_source_corpus_starts(corpus,i))continue;
        XrXirStatus status=xlsp_source_workspace_admit(w,&corpus->documents[i],NULL);
        if(status!=XR_XIR_OK&&status!=XR_XIR_IO&&!xlsp_source_language_status(status))return status;
    }
    return XR_XIR_OK;
}
/* The start of the program is there only while it is compiled. */
static XrXirStatus workspace_program(XlspSourceWorkspace *w,const XlspSourceDocument *start,XlspWorkspaceStage *stage) {
    size_t entry=w->count;
    *stage=XLSP_WORKSPACE_PROJECT;
    XrXirStatus status=xlsp_source_workspace_admit(w,start,NULL);
    if(status!=XR_XIR_OK)return status;
    *stage=XLSP_WORKSPACE_COMPILATION;
    status=xlsp_source_workspace_compile(w,entry,&w->snapshots[w->compiled]);
    if(status==XR_XIR_OK)++w->compiled;
    xr_source_authority_close(w->authorities[entry]);
    w->authorities[entry]=NULL;w->count=entry;
    return status;
}
XR_FUNC XrXirStatus xlsp_source_workspace_build(const XrXirCompileContext *context,const XlspSourceCorpus *corpus,
    XlspSourceWorkspace **output,XlspWorkspaceStage *stage,XrCompileRequestControl *control) {
    if(!corpus||!corpus->documents||!corpus->programs||!corpus->program_count||corpus->program_count>corpus->count||
        !output||*output||!stage)return XR_XIR_BAD_STRUCTURE;
    XlspSourceWorkspace *w=NULL;
    XrXirStatus status=xlsp_source_workspace_begin(context,corpus->count,control,&w,stage);
    if(status!=XR_XIR_OK)return status;
    w->wanted=corpus->wanted;
    *stage=XLSP_WORKSPACE_PROJECT;
    status=workspace_admit_shared(w,corpus);
    for(size_t i=0;i<corpus->program_count&&status==XR_XIR_OK;++i)
        status=workspace_program(w,&corpus->documents[corpus->programs[i]],stage);
    if(status==XR_XIR_OK)status=xir_compile_resource_status(xr_compile_session_poll(w->session));
    if(status!=XR_XIR_OK){xlsp_source_workspace_free(w);return status;}
    *output=w;*stage=XLSP_WORKSPACE_READY;return XR_XIR_OK;
}
XR_FUNC const char *xlsp_workspace_stage_text(XlspWorkspaceStage stage) {
    switch(stage) {
    case XLSP_WORKSPACE_STDLIB: return "the standard library was not found";
    case XLSP_WORKSPACE_PROJECT: return "the project of an open file cannot be used";
    case XLSP_WORKSPACE_COMPILATION: return "the program cannot be read";
    default: return "the query was not carried out";
    }
}
XrXirStatus xlsp_source_workspace_navigation(XlspSourceWorkspace *w,const char *uri,size_t length,
    XrLspPosition position,XlspQueryKind kind,XrJsonValue **out) {
    if(!w)return XR_XIR_BAD_STRUCTURE;
    XrCompileResources *resources=w->context.resources;
    if(kind==XLSP_QUERY_SIGNATURE) {
        XlspSourceSignatureRequest request={resources,w->session,w->snapshots,w->compiled,uri,length,position};
        return xlsp_source_signature_many_json(&request,out);
    }
    if(kind==XLSP_QUERY_HOVER)return xlsp_source_hover_many_json(resources,w->snapshots,w->compiled,uri,length,position,out);
    if(kind==XLSP_QUERY_HIGHLIGHTS)
        return xlsp_source_highlights_many_json(resources,w->snapshots,w->compiled,uri,length,position,out);
    for(size_t i=0;i<w->compiled;++i) {
        XrXirStatus status=xlsp_source_snapshot_read_files(w->snapshots[i]);
        if(status!=XR_XIR_OK)return status;
    }
    return xlsp_source_definition_many_json(resources,w->snapshots,w->compiled,uri,length,position,out);
}

XrXirStatus xlsp_source_workspace_tokens(XlspSourceWorkspace *w,const char *uri,size_t length,XlspSourceTokens **out) {
    if(!w||!uri||length==SIZE_MAX||!out||*out)return XR_XIR_BAD_STRUCTURE;
    for(size_t i=0;i<w->compiled;++i) {
        bool contains=false;XrXirStatus status=xlsp_source_snapshot_contains(w->snapshots[i],uri,length,&contains);
        if(status!=XR_XIR_OK)return status;
        if(contains)return xlsp_source_semantic_tokens(w->snapshots[i],uri,length,out);
    }
    return XR_XIR_UNRESOLVED;
}
XrXirStatus xlsp_source_workspace_inlay(XlspSourceWorkspace *w, const XlspSourceInlayRequest *request, XrJsonValue **out) {
    for (size_t i = 0; i < w->compiled; ++i) {
        bool contains = false;
        XrXirStatus status = xlsp_source_snapshot_contains(w->snapshots[i], request->uri, request->uri_length, &contains);
        if (status != XR_XIR_OK || contains)
            return status == XR_XIR_OK ? xlsp_source_inlay_json(w->snapshots[i], request, out) : status;
    }
    return XR_XIR_UNRESOLVED;
}
