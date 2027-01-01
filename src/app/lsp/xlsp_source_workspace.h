/* Copyright (c) 2026 Xinglei Xu. MIT License. */
#ifndef XLSP_SOURCE_WORKSPACE_H
#define XLSP_SOURCE_WORKSPACE_H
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
 * the programs of the corpus are compiled for the queries. A document in which
 * no program starts may belong to a project that cannot be used; it is left
 * out then. The first program that does not compile fails the build, which
 * preserves the output and describes the mistake, if the caller wants that. An
 * optional request control is borrowed until the workspace is freed. */
XR_FUNC XrXirStatus xlsp_source_workspace_build(const XrXirCompileContext *,const XlspSourceCorpus *,
    XlspSourceWorkspace **,XlspWorkspaceStage *,XlspSourceMistake *,XrCompileRequestControl *);
/* A static text for the client about a build that failed. */
XR_FUNC const char *xlsp_workspace_stage_text(XlspWorkspaceStage,XrXirStatus);
XR_FUNC void xlsp_source_workspace_free(XlspSourceWorkspace *);
/* mode 0 definition, 1 references, 2 document highlights, 3 typed hover, 4 signature help. JSON owns all text. */
XR_FUNC XrXirStatus xlsp_source_workspace_navigation(XlspSourceWorkspace *,
    const char *,size_t,XrLspPosition,unsigned,bool,XrJsonValue **);
XR_FUNC XrXirStatus xlsp_source_workspace_tokens(XlspSourceWorkspace *,const char *,size_t,XlspSourceTokens **);
/* Prepared binding type/parameter projection; complete public inlay includes effects. */
XR_FUNC XrXirStatus xlsp_source_workspace_inlay_bindings(XlspSourceWorkspace *,const char *,size_t,
    const XlspSourceInlayOptions *,XrJsonValue **);
#endif
