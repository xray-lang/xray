/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xtc_xir_workspace.h - Private temporary subtree ownership on one memory owner
 */
#ifndef XTC_XIR_WORKSPACE_H
#define XTC_XIR_WORKSPACE_H
#include "../../base/xcompile_resources.h"

typedef struct XtcXirWorkspace XtcXirWorkspace;
typedef enum XtcXirWorkspaceStatus {
    XTC_XIR_WORKSPACE_OK, XTC_XIR_WORKSPACE_INVALID, XTC_XIR_WORKSPACE_UNRESOLVED,
    XTC_XIR_WORKSPACE_UNSUPPORTED, XTC_XIR_WORKSPACE_BUDGET, XTC_XIR_WORKSPACE_OUT_OF_MEMORY,
    XTC_XIR_WORKSPACE_IO, XTC_XIR_WORKSPACE_IDENTITY_MISMATCH, XTC_XIR_WORKSPACE_REPARSE,
    XTC_XIR_WORKSPACE_PENDING, XTC_XIR_WORKSPACE_MEMORY_LIMIT, XTC_XIR_WORKSPACE_OVERFLOW,
    XTC_XIR_WORKSPACE_SHARING_RETRY, XTC_XIR_WORKSPACE_DISPOSITION_RETRY,
    XTC_XIR_WORKSPACE_DELETE_PENDING_RETRY
} XtcXirWorkspaceStatus;
typedef struct XtcXirWorkspaceLimits { uint32_t path_bytes, depth, enum_bytes; } XtcXirWorkspaceLimits;
typedef struct XtcXirWorkspaceRequest {
    const char *absolute_parent;
    XtcXirWorkspaceLimits limits;
} XtcXirWorkspaceRequest;
typedef struct XtcXirWorkspacePaths { const char *root, *input, *output; } XtcXirWorkspacePaths;
typedef struct XtcXirWorkspaceDiagnostic {
    XtcXirWorkspaceStatus status;
    uint32_t os_error;
    /* Windows-only context for the first failure. nt_status is zero for Win32 calls. */
    uint32_t nt_status;
    uint32_t cleanup_phase, cleanup_step, cleanup_depth;
    bool during_cleanup;
} XtcXirWorkspaceDiagnostic;

/* Copies and preallocates through the supplied memory owner without disk I/O.
 * Output must be NULL and remains unchanged on failure. Calls are serial.
 * Limits include the root in depth; enum_bytes must hold one NTFS or ReFS name.
 * Windows requires a drive-absolute parent; POSIX requires an absolute one. */
XR_FUNC XtcXirWorkspaceStatus xtc_xir_workspace_new(XrCompileResources *resources,
    const XtcXirWorkspaceRequest *request, XtcXirWorkspace **output);
/* Creates root/input/output exactly once. Any failure keeps this owner and
 * every partial creation for close. Windows: local drive-absolute NTFS or ReFS only.
 * POSIX: mkdirat under the identity-checked parent descriptor, mode 0700. */
XR_FUNC XtcXirWorkspaceStatus xtc_xir_workspace_create(XtcXirWorkspace *owner);
/* On Windows, creates the same identity-pinned subtree with a protected DACL
 * owned by the process user. Its inheritable grant admits compiler children
 * using that account. The effective caller must have the same user identity.
 * On other platforms this creation mode is unsupported. */
XR_FUNC XtcXirWorkspaceStatus xtc_xir_workspace_create_restricted(XtcXirWorkspace *owner);
/* Description only: paths can describe a partial failed create. */
XR_FUNC const XtcXirWorkspacePaths *xtc_xir_workspace_paths(const XtcXirWorkspace *owner);
XR_FUNC XrCompileResources *xtc_xir_workspace_resources(const XtcXirWorkspace *owner);
XR_FUNC XtcXirWorkspaceStatus xtc_xir_workspace_status(const XtcXirWorkspace *owner);
XR_FUNC const XtcXirWorkspaceDiagnostic *xtc_xir_workspace_diagnostic(const XtcXirWorkspace *owner);
/* Caller must first complete all processes and release borrowed leases.
 * Deletes ordinary descendants of the original private root, never follows a
 * reparse point, and only unlinks the named entry of a regular hard link.
 * No new heap allocation or memory admission is needed; POSIX enumeration
 * uses the C library's directory streams, outside the compile ledger. Each explicit OS call
 * and existing lease-owner release consumes one step; the latter's internal ancestor cleanup
 * is indivisible. A positive finite step_limit is not a real-time deadline.
 * Non-OK results retain all remaining responsibility. PENDING resumes the
 * step budget. SHARING_RETRY preserves an enumerated Windows file for a later
 * identity-checked open. DELETE_PENDING_RETRY preserves a named child for a
 * later relative open while its deletion is still pending. DISPOSITION_RETRY
 * preserves the exact open deletion handle after a writable regular file
 * could not be deleted. Retries leave the sticky diagnostic intact. OK frees/nulls;
 * read the sticky first hard error before closing. NULL is already closed. */
XR_FUNC XtcXirWorkspaceStatus xtc_xir_workspace_close(XtcXirWorkspace **owner, uint32_t step_limit);
#endif // XTC_XIR_WORKSPACE_H
