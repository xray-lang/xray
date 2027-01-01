/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_workspace_internal.h - Private immutable workspace owner layout
 *
 * KEY CONCEPT:
 *   Optional query adapters share ownership without adding baseline link edges.
 */
#ifndef XLSP_SOURCE_WORKSPACE_INTERNAL_H
#define XLSP_SOURCE_WORKSPACE_INTERNAL_H
#include "xlsp_source_snapshot_internal.h"
#include "xlsp_source_workspace.h"
#include "../../api/xsource_paths.h"
#include "../../api/xsource_authority.h"
struct XlspSourceWorkspace {
    XrXirCompileContext context;
    XrCompilerSession *session;
    XrStdlibPath stdlib;
    XrSourceAuthority **authorities;
    XlspSourceAdmittedDocument *entries; // What every compilation reads
    size_t count, capacity;
    XlspSourceSnapshot **snapshots;      // The programs that queries look at
    size_t compiled;
    const char *wanted;                  // Borrowed during the build; the name to complete
};

/* The steps of a build, for a caller that goes on after a document failed.
 * The documents are borrowed until the last compilation. */
/* An empty workspace with room for so many documents. Failure preserves output. */
XR_FUNC XrXirStatus xlsp_source_workspace_begin(const XrXirCompileContext *,size_t,XrCompileRequestControl *,
    XlspSourceWorkspace **,XlspWorkspaceStage *);
/* Finds the project of the document and lets every later compilation read its
 * text instead of the file. Failure leaves the workspace as it was. */
XR_FUNC XrXirStatus xlsp_source_workspace_admit(XlspSourceWorkspace *,const XlspSourceDocument *,XrManifestDiagnostic *);
/* Finds out what the names mean in the program that starts at one admitted document. */
XR_FUNC XrXirStatus xlsp_source_workspace_compile(XlspSourceWorkspace *,size_t,XlspSourceSnapshot **);
/* Checks that program as `xray check` does. */
XR_FUNC XrXirStatus xlsp_source_workspace_check(XlspSourceWorkspace *,size_t,XrXirSourceResult *,
    XrXirSourceFailure *);
/* True for a mistake of the program, as opposed to a limit or the machine. */
static inline bool xlsp_source_language_status(XrXirStatus status) {
    return status==XR_XIR_BAD_STRUCTURE||status==XR_XIR_BAD_TYPE||status==XR_XIR_BAD_VALUE||
        status==XR_XIR_UNRESOLVED||status==XR_XIR_UNSUPPORTED;
}
#endif // XLSP_SOURCE_WORKSPACE_INTERNAL_H
