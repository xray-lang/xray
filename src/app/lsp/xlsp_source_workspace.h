/* Copyright (c) 2026 Xinglei Xu. MIT License. */
#ifndef XLSP_SOURCE_WORKSPACE_H
#define XLSP_SOURCE_WORKSPACE_H
#include "xlsp_source_navigation.h"
#include "xlsp_source_inlay.h"
#include "../../base/xcompile_request.h"
typedef struct XlspSourceWorkspace XlspSourceWorkspace;
typedef struct XlspSourceWorkspaceFailure {
    bool present;
    XrXirSourceDiagnostic diagnostic;
    XrXirSourceFailure source; /* Owns the exact Source path and scalar display facts. */
    size_t document_id; /* One-based original input, zero for non-overlay diagnostics. */
} XlspSourceWorkspaceFailure;
XR_FUNC void xlsp_source_workspace_failure_free(XlspSourceWorkspaceFailure *);
/* One synchronous transaction and one ledger for real stdlib selection,
 * Catalog, authorities, Session, all overlays and root query snapshots.
 * Failure preserves output. No global Session or old analyzer participates.
 * Optional request control is borrowed through workspace destruction, including
 * its parser Session; snapshots retain only memory, never this callback. */
XR_FUNC XrXirStatus xlsp_source_workspace_build(const XrXirCompileContext *,
    const XlspSourceDocument *,size_t,XlspSourceWorkspace **,unsigned *stage,XlspSourceWorkspaceFailure *,XrCompileRequestControl *);
XR_FUNC void xlsp_source_workspace_free(XlspSourceWorkspace *);
/* mode 0 definition, 1 references, 2 document highlights, 3 typed hover, 4 signature help. JSON owns all text. */
XR_FUNC XrXirStatus xlsp_source_workspace_navigation(XlspSourceWorkspace *,
    const char *,size_t,XrLspPosition,unsigned,bool,XrJsonValue **);
XR_FUNC XrXirStatus xlsp_source_workspace_tokens(XlspSourceWorkspace *,const char *,size_t,
    const XrLspRange *,XlspSourceTokens **);
/* All containing roots must agree on the actual lexical declaration kind. */
XR_FUNC XrXirStatus xlsp_source_workspace_declaration_kind(XlspSourceWorkspace *,
    const char *,size_t,XrLspPosition,XrXirSourceDeclarationKind *);
/* Prepared binding type/parameter projection; complete public inlay includes effects. */
XR_FUNC XrXirStatus xlsp_source_workspace_inlay_bindings(XlspSourceWorkspace *,const char *,size_t,
    const XlspSourceInlayOptions *,XrJsonValue **);
#endif
