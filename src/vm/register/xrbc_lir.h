/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_lir.h - Owned register bytecode compiled from immutable scalar SSA.
 *
 * KEY CONCEPT:
 *   The compiler reads only public LIR views. Publication is atomic and the
 *   resulting program never borrows its input module or diagnostic strings.
 */
#ifndef XRBC_LIR_H
#define XRBC_LIR_H

#include "xrbc.h"
#include "lir/xlir.h"
#include "lir/xlir_test_plan.h"
#include "runtime/native/xnative_locations.h"

typedef struct XrRbcProgram XrRbcProgram;
typedef enum {
    XR_RBC_COMPILE_OK,
    XR_RBC_COMPILE_INVALID,
    XR_RBC_COMPILE_UNSUPPORTED,
    XR_RBC_COMPILE_LIMIT,
    XR_RBC_COMPILE_OUT_OF_MEMORY
} XrRbcCompileStatus;

typedef struct {
    XrRbcCompileStatus status;
    uint32_t function, block, instruction, line, column;
    // Long paths are truncated; the diagnostic owns the retained prefix.
    char path[256], message[192];
} XrRbcCompileDiagnostic;

// Entry identifies the execution root in the compiler's finished LIR.
// Paranoid builds recheck the input and the sealed bytecode image. Output
// must initially be NULL and remains NULL on failure. INTCAST converts between
// signed and unsigned integers of widths 8, 16, 32 and 64. ITOF rounds
// each of those widths directly to the requested F32 or F64 precision.
// F64 supports negation, arithmetic, comparison and conversion to signed I64.
// F32_TO_F64 widens the low 32 bits exactly. Typed F32 arguments and F32
// arithmetic results (NEG, ADD, SUB, MUL, DIV) have zero high bits and use
// 0x7fc00000 for NaN. F32 comparisons preserve IEEE unordered semantics.
// F64_TO_F32 uses nearest-even with signed overflow to infinity and
// canonicalizes NaN. Same-width FCAST is unsupported.
// Native calls bind the shared i64 output and fixed typed system
// clocks and the I64-to-I64 UTC offset query. F64 arguments
// retain every payload bit. I64 cells belong to an activation and may be
// transported through verified internal calls and block parameters. Cells
// cannot be host entry arguments, results, constants or native arguments.
// Verified literal-address/length pairs used only by direct String output are
// compile-time operands, not general PTR/U64 values or register contents.
// The Program owns the selected immutable bytes independently of its input.
// Closed I64/String Array roles use the common canonical runtime. Array values
// preserve exact element kinds through calls, selected edges and typed spills.
// Literal operands are copied as real register/spill locations, including an
// empty or larger-than-register-bank constructor. Language copies require an
// explicit ARRAY_RETAIN; SSA edges and returns transfer the existing owner.
// Array cells remain activation-bound. Block-local cells retire at their real
// CFG point, while module payloads use the same Array carrier and layout owner.
XR_FUNC XrRbcCompileStatus xr_rbc_compile(const XrLirModule *input, XrLirFunction entry,
    XrRbcProgram **output, XrRbcCompileDiagnostic *diagnostic);
typedef struct XrRbcLirPackageI64Symbol {
    XrLirFunction declaration;
    const char *symbol;
    size_t symbol_length;
    int64_t (*bridge)(int64_t);
} XrRbcLirPackageI64Symbol;
typedef struct XrRbcLirPackageI64Provider {
    const XrRbcLirPackageI64Symbol *symbols;
    size_t symbol_count;
    XrRbcCodeLease lease;
} XrRbcLirPackageI64Provider;
/* A trusted caller must already have authorized this provider for the package
 * that admitted the source. Symbols are explicitly resolved for exact declaration
 * handles in this input. Admission matches their C names and takes affinity from
 * LIR. Successful code owns copied typed bridges and the implementation lease. */
XR_FUNC XrRbcCompileStatus xr_rbc_compile_with_package_i64(const XrLirModule *, XrLirFunction,
    const XrRbcLirPackageI64Provider *, XrRbcProgram **, XrRbcCompileDiagnostic *);
XR_FUNC void xr_rbc_program_destroy(XrRbcProgram *program);
// Every Program supplies a code-only executable lease to prepared executions.
// Preparation snapshots the module descriptor and retains its Layout separately,
// so destroying Program releases its shell without invalidating an execution.
// The code owner never retains State or Layout. Raw modules can retain a code owner
// explicitly or keep their original immutable borrowed lifetime.
XR_FUNC XrRbcStatus xr_rbc_program_prepare(const XrRbcProgram *program, const uint64_t *arguments,
    size_t argument_count, XrRbcExecution **output);
// The view and everything reachable through it borrow the immutable program.
// Program preparation trusts the sealed image outside paranoid builds.
// Passing this view to raw preparation always requires full admission.
// Writing through a cast or changing nested descriptors violates
// this API, including while no execution is active. Opaque metadata owners
// expose lifetime operations, not mutation of the admitted representation.
XR_FUNC const XrRbcModule *xr_rbc_program_view(const XrRbcProgram *program);
/* True when the admitted program contains one nullable-text host leaf, so its
 * execution must install the receiving binding that leaf publishes into. */
XR_FUNC bool xr_rbc_program_receives_text_result(const XrRbcProgram *program);
// Borrowed immutable metadata, including a real owner for empty tables. Retain
// before using it beyond Program destruction; release only references you own.
XR_FUNC XrtLocationOwner *xr_rbc_program_locations(const XrRbcProgram *program);

typedef struct XrRbcTestSession XrRbcTestSession;
/* The caller selects authorized root-module roles from the same LIR plan.
 * The session owns one immutable image and preserves State across actions. */
XR_FUNC XrRbcCompileStatus xr_rbc_test_session_compile(const XrLirModule *, XrLirFunction initializer,
    const XrLirFunction *actions, uint32_t count, XrRbcTestSession **, XrRbcCompileDiagnostic *);
XR_FUNC XrRbcCompileStatus xr_rbc_test_session_compile_with_metadata_close(const XrLirModule *,
    XrLirFunction initializer, const XrLirFunction *actions, uint32_t count, XrtMetadataCloser,
    XrRbcTestSession **, XrRbcCompileDiagnostic *);
/* Private synchronous deadline qualification. Only the exact selected role
 * can use the supplied budget, through its already-verified cleanup guards. */
XR_FUNC XrRbcCompileStatus xr_rbc_test_session_compile_plan(const XrLirTestPlan *, const XrLirFunction *actions,
    uint32_t count, XrRbcTestSession **, XrRbcCompileDiagnostic *);
XR_FUNC XrRbcCompileStatus xr_rbc_test_session_compile_with_deadline(const XrLirTestPlan *, uint32_t role,
    const XrLirFunction *actions, uint32_t count, uint32_t milliseconds, XrRbcTestSession **, XrRbcCompileDiagnostic *);
XR_FUNC XrRbcStatus xr_rbc_test_session_run(XrRbcTestSession *, uint32_t action, XrRbcOutcome **);
XR_FUNC XrRbcStatus xr_rbc_test_session_run_with_retirement_hook(XrRbcTestSession *, uint32_t action,
    const XrtTestRetirementHook *, XrRbcOutcome **);
typedef enum XrRbcTestActionStage {
    XR_RBC_TEST_ACTION_REJECTED,
    XR_RBC_TEST_ACTION_INITIALIZATION,
    XR_RBC_TEST_ACTION_PREPARE,
    XR_RBC_TEST_ACTION_INVOKE
} XrRbcTestActionStage;
/* Reports how far this request reached, including failures without an outcome. */
XR_FUNC XrRbcStatus xr_rbc_test_session_run_detailed(XrRbcTestSession *, uint32_t action,
    const XrtTestActionReport *, XrRbcOutcome **, XrRbcTestActionStage *);
/* Borrow control only for this action's execution, after module initialization. */
XR_FUNC XrRbcStatus xr_rbc_test_session_run_controlled(XrRbcTestSession *, uint32_t action,
    const XrtHostExecutionControl *, XrRbcOutcome **, XrRbcTestActionStage *);
XR_FUNC XrOsIoStatus xr_rbc_test_session_free(XrRbcTestSession **);

#endif  // XRBC_LIR_H
