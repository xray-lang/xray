/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower.h - Owned scalar lowering from source-backed Closed Checked XIR
 *
 * KEY CONCEPT:
 *   Checked inputs are borrowed synchronously. Both successful modules and
 *   failed diagnostics own the metadata they publish to their caller.
 */
#ifndef XLIR_LOWER_H
#define XLIR_LOWER_H
#include "xlir.h"
#include "types/xty_declarations.h"
#include "shared/xr_overflow_checks.h"

typedef struct XrXirArtifact XrXirArtifact;
typedef struct XrXirSourceSnapshot XrXirSourceSnapshot;
typedef struct XrLirLowerRequest {
    const XrXirArtifact *closed;
    const XrXirSourceSnapshot *snapshot;
    XrOverflowChecks overflow_checks;
    /* Expand small direct calls after holding, including managed ones. The
     * products set it; a request that inspects call shapes leaves it off. */
    bool inline_calls;
} XrLirLowerRequest;
typedef struct XrLirLowered {
    XrLirModule *module;
    XrLirFunction entry;
} XrLirLowered;
typedef struct XrLirLowerFailure {
    XrLirDiagnostic diagnostic;
    char *owned_path;
    /* A reachable slot needs a module instance that this entry omits. */
    bool missing_module_state;
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    const char *site_file;
    unsigned site_line;
#endif
} XrLirLowerFailure;

typedef struct XrLirTestBinding {
    XrXirTestRole role;
    uint32_t function;
    const char *name;
    size_t name_length;
    uint32_t timeout_milliseconds;
    uint32_t panic_code;
    bool synchronous, automatic_deadline;
} XrLirTestBinding;

/* Output and optional failure must initially be empty. The snapshot must
 * correspond to the source of the supplied specialization. An unsupported
 * operation never publishes a partial module or selects another executor.
 * Published modules have passed String reference elision, so a copy binding
 * that would only be dropped shares its source's reference instead. */
/* Each complete execution owns fresh typed module storage. Initializers run
 * in dependency order, and functions receive one trailing state capability
 * only when their direct-call closure accesses module slots. Publication and
 * actual reads retain their original control-flow positions. */
XR_FUNC XrLirStatus xr_lir_lower_program_checked(const XrLirLowerRequest *, XrLirLowered *,
                                                 XrLirLowerFailure *);
/* A Closed function whose compiled code the program links under SYMBOL; no
 * symbol means none. The source compiler proves the match. Function values
 * retain their ordinary callable identity and forward to the linked code
 * through a typed body. */
typedef struct XrLirLibraryEntry {
    uint32_t function;
    const char *symbol;
} XrLirLibraryEntry;
XR_FUNC XrLirStatus xr_lir_lower_program_with_archive(const XrLirLowerRequest *,
    XrLirLibraryEntry, XrLirLowered *, XrLirLowerFailure *);
/* Run the ordinary module initializers before one verified root @test. The
 * selected ordinal is from this Closed artifact. Each startup owns fresh state. */
XR_FUNC XrLirStatus xr_lir_lower_test_checked(const XrLirLowerRequest *, uint32_t closed_function,
                                              XrLirLowered *, XrLirLowerFailure *);
/* Lower ordinary initializers and the given root roles into one module. The
 * entry runs only the initializers. On success each row's Closed ordinal is
 * replaced by its LIR ordinal, or UINT32_MAX for a skipped row. */
XR_FUNC XrLirStatus xr_lir_lower_test_plan_checked(const XrLirLowerRequest *,
    XrLirTestBinding *, uint32_t count, XrLirLowered *, XrLirLowerFailure *);
/* A local numerical observation skips initialization. The original program
 * must have no slots, and the retained selected function's transitive direct
 * calls must be scalar and effect-free. This is not a complete execution. */
XR_FUNC XrLirStatus xr_lir_lower_local_checked(const XrLirLowerRequest *, uint32_t closed_function,
                                               XrLirLowered *, XrLirLowerFailure *);
/* Lower the ordinary, nongeneric export already selected by the build
 * producer from its canonical Checked standard library root. Retain the
 * selected direct-call closure without constructing module storage or an
 * executable wrapper. The scalar C emitter separately admits its ABI. */
XR_FUNC XrLirStatus xr_lir_lower_stdlib_export_checked(const XrLirLowerRequest *,
    uint32_t closed_function, XrLirLowered *, XrLirLowerFailure *);
XR_FUNC void xr_lir_lowered_free(XrLirLowered *);
XR_FUNC void xr_lir_lower_failure_free(XrLirLowerFailure *);

#endif  // XLIR_LOWER_H
