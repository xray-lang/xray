/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_source.h - Owned LIR from one synchronous source compilation
 *
 * KEY CONCEPT:
 *   Both execution backends receive the same complete source root. Temporary
 *   frontend and specialization owners retire before the result is published.
 */
#ifndef XLIR_SOURCE_H
#define XLIR_SOURCE_H

#include "xlir_lower.h"
#include "xir/xxir_source.h"

typedef enum XrLirSourceStatus {
    XR_LIR_SOURCE_OK,
    XR_LIR_SOURCE_BAD_ARGUMENT,
    XR_LIR_SOURCE_PREPARATION_FAILED,
    XR_LIR_SOURCE_CHECK_FAILED,
    XR_LIR_SOURCE_SPECIALIZATION_FAILED,
    XR_LIR_SOURCE_LOWER_FAILED,
    XR_LIR_SOURCE_OPTIMIZATION_FAILED,
    XR_LIR_SOURCE_TEST_SELECTION_FAILED
} XrLirSourceStatus;

/* The caller may fill in the listener, which hears why each written function
 * can wait. The counts are of the functions that the program needs. */
typedef struct XrLirSuspendReport {
    XrXirWaitListener listener;
    uint32_t functions, waiting;
    bool collected;
} XrLirSuspendReport;

typedef struct XrLirSourceRequest {
    XrCompileResources *resources;
    const char *entry_path;
    const char *stdlib_path;
    bool optimize;
    const XrModuleIdentityAuthority *authority;
    struct XrLockfile *lockfile;
    XrXirTarget target;
    /* Passed to lowering; see XrLirLowerRequest.inline_calls. */
    bool inline_calls;
    XrOverflowChecks overflow_checks;
} XrLirSourceRequest;

typedef struct XrXirBuiltinStdlibModule XrXirBuiltinStdlibModule;

typedef struct XrLirSourceFailure {
    XrLirSourceStatus stage;
    XrXirSourceDiagnostic source;
    XrXirSourceFailure source_failure;
    XrXirStatus specialization_status;
    XrLirLowerFailure lower;
} XrLirSourceFailure;

/* Borrow the request and its strings synchronously. Output and failure must be
 * empty. Success owns its LIR independently of the request, parser, checked
 * artifact and caller's memory-owner reference. Failure preserves output and
 * owns any diagnostic path/report until failure_free. The explicit stdlib path
 * is forwarded unchanged to module resolution. No executor is selected here. */
XR_FUNC XrLirSourceStatus xr_lir_compile_source(const XrLirSourceRequest *request,
    XrLirLowered *output, XrLirSourceFailure *failure);
/* Compile one explicitly selected root @test with no explicit deadline
 * through the same Source and Closed path. The caller owns scheduling. */
/* Optional producer archive borrowed for this same source compilation. */
XR_FUNC XrLirSourceStatus xr_lir_compile_source_with_archive(const XrLirSourceRequest *,
    const XrXirBuiltinStdlibModule *, XrLirLowered *, XrLirSourceFailure *);

/* Collect Checked suspend counts for Closed instances before backend reachability.
 * The report remains available if a later backend stage rejects the program. */
XR_FUNC XrLirSourceStatus xr_lir_compile_source_with_report(const XrLirSourceRequest *,
    const XrXirBuiltinStdlibModule *, XrLirSuspendReport *, XrLirLowered *, XrLirSourceFailure *);

/* Borrow the entry project's exact native package through source admission. */
XR_FUNC XrLirSourceStatus xr_lir_compile_project_source(const XrLirSourceRequest *,
    const XrXirBuiltinStdlibModule *, const struct XrNativePackagePlan *, XrLirSuspendReport *,
    XrLirLowered *, XrLirSourceFailure *);

XR_FUNC XrLirSourceStatus xr_lir_compile_test_source(const XrLirSourceRequest *request,
    const char *test_name, XrLirLowered *output, XrLirSourceFailure *failure);
XR_FUNC void xr_lir_source_failure_free(XrLirSourceFailure *failure);

#endif // XLIR_SOURCE_H
