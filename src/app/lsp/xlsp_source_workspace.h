/* Copyright (c) 2026 Xinglei Xu. MIT License. */
#ifndef XLSP_SOURCE_WORKSPACE_H
#define XLSP_SOURCE_WORKSPACE_H
#include "xlsp_query_params.h"
#include "xlsp_source_navigation.h"
#include "xlsp_source_inlay.h"
#include "../../base/xcompile_request.h"
typedef struct XlspSourceWorkspace XlspSourceWorkspace;
/* How far a build came; anything but READY names the step that failed. */
typedef enum XlspWorkspaceStage {
    XLSP_WORKSPACE_READY,
    XLSP_WORKSPACE_ALLOCATION,
    XLSP_WORKSPACE_STDLIB,
    XLSP_WORKSPACE_SESSION,
    XLSP_WORKSPACE_PROJECT,
    XLSP_WORKSPACE_COMPILATION
} XlspWorkspaceStage;
/* One synchronous transaction and one ledger for the standard library, the
 * projects, the session and all texts. Every document replaces its file, and
 * the programs of the corpus are read for the queries. A document in which no
 * program starts may belong to a project that cannot be used; it is left out
 * then. Mistakes of a program do not fail the build. Failure preserves the
 * output. An optional request control is borrowed until the workspace is freed. */
XR_FUNC XrXirStatus xlsp_source_workspace_build(const XrXirCompileContext *,const XlspSourceCorpus *,
    XlspSourceWorkspace **,XlspWorkspaceStage *,XrCompileRequestControl *);
/* A static text for the client about a build that failed. */
XR_FUNC const char *xlsp_workspace_stage_text(XlspWorkspaceStage);
XR_FUNC void xlsp_source_workspace_free(XlspSourceWorkspace *);
/* The definition, the highlights, the hover or the help for a call. */
XR_FUNC XrXirStatus xlsp_source_workspace_navigation(XlspSourceWorkspace *,
    const char *,size_t,XrLspPosition,XlspQueryKind,XrJsonValue **);
XR_FUNC XrXirStatus xlsp_source_workspace_tokens(XlspSourceWorkspace *,const char *,size_t,XlspSourceTokens **);
/* Prepared binding type/parameter projection; complete public inlay includes effects. */
XR_FUNC XrXirStatus xlsp_source_workspace_inlay_bindings(XlspSourceWorkspace *,const char *,size_t,
    const XlspSourceInlayOptions *,XrJsonValue **);
#endif
