/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c.h - Owned portable C for an explicit scalar execution root
 *
 * KEY CONCEPT:
 *   The selected zero-argument function keeps its typed result. An execution
 *   adapter chooses how to consume it; emission never invents a source main.
 */
#ifndef XLIR_C_H
#define XLIR_C_H
#include "xlir.h"
#include "xlir_types.h"
#include "xlir_test_plan.h"
#include "../base/xcompile_request.h"

typedef enum XrLirCStatus {
    XR_LIR_C_OK,
    XR_LIR_C_BAD_ARGUMENT,
    XR_LIR_C_INVALID_LIR,
    XR_LIR_C_UNSUPPORTED,
    XR_LIR_C_OUT_OF_MEMORY,
    XR_LIR_C_BUDGET,
    XR_LIR_C_CANCELLED,
    XR_LIR_C_MEMORY_LIMIT,
    XR_LIR_C_OVERFLOW,
    XR_LIR_C_DEADLINE,
    XR_LIR_C_CLOCK_FAILURE
} XrLirCStatus;

typedef struct XrLirCRequest {
    const XrLirModule *module;
    XrLirFunction entry;
    XrCompileResources *resources;
    const char *translation_unit;
    XrCompileRequestControl *control;
} XrLirCRequest;

typedef struct XrLirCOutput {
    char *bytes;
    size_t length;
    XrLirType entry_result;
    XrLirTypeView entry_shape;
    XrLirTypeLayout entry_layout;
} XrLirCOutput;

typedef struct XrLirCDiagnostic {
    XrLirCStatus status;
    uint32_t function, block, instruction;
    XrLirSource source;
    char message[192];
} XrLirCDiagnostic;

typedef struct XrLirValueLayouts XrLirValueLayouts;
typedef struct XrLirValueHomes XrLirValueHomes;

/* The public consumption boundary validates the finished module, then admits
 * only the selected direct-call closure. Inputs are borrowed synchronously.
 * Diagnostics borrow source paths until module destruction. Output must be
 * empty; failure publishes no text. Successful text owns its resource block
 * independently of the module and the caller's memory-owner reference. Control
 * is optional and borrowed only during this call; NULL disables request polling.
 * A supplied control shares its existing absolute deadline without resetting it.
 * Callbacks must keep all borrowed inputs live and unchanged. Polls occur at IR
 * traversal and validation boundaries, including immediately before publication.
 * Neither output nor its memory owner retains the control or parent request. Every TU
 * passes the mandatory existing W1-W4 ICE boundary before publication.
 * Result shape and layout are owned POD facts, including after module retirement.
 * xray_lir_entry has no parameters and keeps entry_result as its C result type.
 * With an output or possible arithmetic panic dependency it establishes the
 * runtime scope before invoking the complete selected root. Ordinary calls target typed workers;
 * without that dependency the root stays a direct function. Pure numeric leaves
 * can require the public runtime declarations without establishing an execution.
 * The complete TU, including the bound wrapper, is verified before publication.
 * There is no process exit-code mapping. */
XR_FUNC XrLirCStatus xr_lir_emit_c(const XrLirCRequest *, XrLirCOutput *, XrLirCDiagnostic *);
/* Emit the same typed root with a process main that discards its result. The
 * complete translation unit passes W1-W4 before publication. */
XR_FUNC XrLirCStatus xr_lir_emit_c_standalone(const XrLirCRequest *, XrLirCOutput *, XrLirCDiagnostic *);
/* Emit a translation unit for a C host to link with its own main. The ordinary
 * result type is also the result of xray_lir_entry_hosted(const XrtHostLoop *,
 * XrtSynchronousRoot, void *). The hosted entry invokes the program root,
 * enters the caller's loop while guest tasks and state are live, and uninstalls
 * before the normal runtime drain. It uses the standalone failure boundary.
 * Both entries pass W1-W4. */
XR_FUNC XrLirCStatus xr_lir_emit_c_hosted(const XrLirCRequest *, XrLirCOutput *, XrLirCDiagnostic *);
/* Private test file. The caller selects authorized roles from the same plan.
 * Emission owns a single initializer and a table of typed action callbacks. */
XR_FUNC XrLirCStatus xr_lir_emit_c_test_session(const XrLirCRequest *, const XrLirFunction *actions,
    uint32_t count, XrLirCOutput *, XrLirCDiagnostic *);
/* Emit the exact synchronous qualification action and its bound private session entry. */
XR_FUNC XrLirCStatus xr_lir_emit_c_test_session_plan(const XrLirCRequest *, const XrLirTestPlan *,
    const XrLirFunction *actions, uint32_t count, XrLirCOutput *, XrLirCDiagnostic *);
/* Build-time export for a definition already selected by the caller's
 * module authority. The borrowed symbol supplies only C linkage and has the
 * xray_stdlib_ prefix. The closed scalar call graph keeps its typed parameters
 * and result, and cannot depend on execution state, managed values or guest
 * fault handling. The ordinary emitter and W1-W4 own publication. */
XR_FUNC XrLirCStatus xr_lir_emit_c_scalar_export(const XrLirCRequest *,
    const char *symbol, XrLirCOutput *, XrLirCDiagnostic *);
XR_FUNC void xr_lir_c_output_free(XrLirCOutput *);
#endif  // XLIR_C_H
