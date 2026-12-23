/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_test_plan.h - Private compiler-owned test role inventory
 */
#ifndef XLIR_TEST_PLAN_H
#define XLIR_TEST_PLAN_H

#include "xlir_source.h"
#include "types/xty_declarations.h"

typedef struct XrLirTestPlan XrLirTestPlan;

typedef struct XrLirTestPlanRole {
    XrXirTestRole role;
    const char *name;
    size_t name_length;
    XrLirFunction function;
    /* Checked declaration metadata. Only a valid function permits a start. */
    uint32_t timeout_milliseconds;
    uint32_t panic_code;
    bool synchronous; /* Proven on the exact Closed function; absent if excluded. */
} XrLirTestPlanRole;

typedef struct XrLirTestCatalogEntry {
    uint32_t closed_function;
    uint32_t timeout_milliseconds;
    uint32_t panic_code;
} XrLirTestCatalogEntry;

typedef struct XrLirTestCatalogView {
    XrFingerprint source_sha256;
    const XrLirTestCatalogEntry *entries;
    uint32_t count;
} XrLirTestCatalogView;

/* One verified module owns an initialization-only entry and all enabled root
 * roles. Rows follow source declaration order. Skipped rows have no function
 * handle. Views and handles borrow the plan; no role is executed here. */
XR_FUNC XrLirSourceStatus xr_lir_compile_test_plan(const XrLirSourceRequest *,
    XrLirTestPlan **, XrLirSourceFailure *);
/* A file selects tests by substring, or all tests when empty. An isolated
 * action instead names one exact root declaration that expects a panic. */
typedef struct XrLirTestSelection {
    const char *substring;
    const char *panic_name;
} XrLirTestSelection;
/* Check the whole file once, then admit only matching test roots and their
 * hooks. Excluded rows still report their Checked name and role without a
 * function. If no test is selected, there is no initializer to execute. */
XR_FUNC XrLirSourceStatus xr_lir_compile_test_plan_selected(const XrLirSourceRequest *,
    XrLirTestSelection, XrLirTestPlan **, XrLirSourceFailure *);
/* Compile the complete suite and retain the same-operation raw digest and
 * Closed identities. The catalog follows the role inventory, including skips.
 * Catalog IDs carry no execution authority. */
XR_FUNC XrLirSourceStatus xr_lir_compile_test_catalog(const XrLirSourceRequest *,
    XrLirTestPlan **, XrLirSourceFailure *);
XR_FUNC bool xr_lir_test_plan_catalog(const XrLirTestPlan *, XrLirTestCatalogView *);
XR_FUNC XrLirFunction xr_lir_test_plan_initializer(const XrLirTestPlan *);
XR_FUNC uint32_t xr_lir_test_plan_role_count(const XrLirTestPlan *);
XR_FUNC XrLirStatus xr_lir_test_plan_role_at(const XrLirTestPlan *, uint32_t ordinal,
    XrLirTestPlanRole *);
/* Exact role and owner check for future callers receiving a function handle. */
XR_FUNC XrLirStatus xr_lir_test_plan_check_role(const XrLirTestPlan *, uint32_t ordinal,
    XrLirFunction);
typedef struct XrLirTestDeadline {
    uint32_t action; /* One-based action position in the caller's selected table. */
    uint32_t function, milliseconds;
} XrLirTestDeadline;
typedef struct XrLirTestDeadlines {
    const XrLirTestDeadline *items;
    uint32_t count;
} XrLirTestDeadlines;

static inline bool xr_lir_test_deadlines_include(XrLirTestDeadlines deadlines, uint32_t function) {
    for (uint32_t i = 0; i < deadlines.count; ++i)
        if (deadlines.items[i].function == function) return true;
    return false;
}
XR_FUNC uint32_t xr_lir_test_plan_deadline_count(const XrLirTestPlan *);
XR_FUNC const char *xr_lir_test_plan_select_deadlines(const XrLirTestPlan *, const XrLirFunction *,
    uint32_t action_count, XrLirTestDeadline *, uint32_t deadline_count);
/* Returns a diagnostic on refusal, leaving the selection untouched. */
XR_FUNC const char *xr_lir_test_plan_select_deadline(const XrLirTestPlan *, uint32_t ordinal,
    const XrLirFunction *actions, uint32_t count, uint32_t milliseconds, XrLirTestDeadline *);
/* Called only after complete LIR verification of the selected plan's module. */
XR_FUNC bool xr_lir_test_deadline_root_guarded(const XrLirModule *, uint32_t function);
XR_FUNC void xr_lir_test_plan_free(XrLirTestPlan *);

#endif // XLIR_TEST_PLAN_H
