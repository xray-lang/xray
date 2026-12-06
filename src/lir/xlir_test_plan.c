/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_test_plan.c - Read-only consumers of the owned test plan
 */
#include "xlir_test_plan_internal.h"

XR_FUNC bool xr_lir_test_plan_catalog(const XrLirTestPlan *plan, XrLirTestCatalogView *output) {
    if (!plan || !plan->catalog || !output) return false;
    *output = (XrLirTestCatalogView){plan->source_sha256, plan->catalog, plan->role_count};
    return true;
}

XR_FUNC XrLirFunction xr_lir_test_plan_initializer(const XrLirTestPlan *plan) {
    return plan ? plan->lowered.entry : (XrLirFunction){0};
}

XR_FUNC uint32_t xr_lir_test_plan_role_count(const XrLirTestPlan *plan) {
    return plan ? plan->role_count : 0;
}

XR_FUNC XrLirStatus xr_lir_test_plan_role_at(const XrLirTestPlan *plan, uint32_t ordinal,
    XrLirTestPlanRole *output) {
    if (!plan || ordinal >= plan->role_count || !output) return XR_LIR_INVALID_ARGUMENT;
    const XrLirTestBinding *role = &plan->roles[ordinal];
    XrLirTestPlanRole view = {.role = role->role, .name = role->name, .name_length = role->name_length,
        .timeout_milliseconds = role->timeout_milliseconds, .synchronous = role->synchronous};
    if (role->function != UINT32_MAX && role->role != XR_XIR_TEST_ROLE_SKIP) {
        XrLirStatus status = xr_lir_function_at(plan->lowered.module, role->function, &view.function);
        if (status != XR_LIR_OK) return status;
    }
    *output = view;
    return XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_test_plan_check_role(const XrLirTestPlan *plan, uint32_t ordinal,
    XrLirFunction function) {
    XrLirTestPlanRole role;
    if (!function.id || xr_lir_test_plan_role_at(plan, ordinal, &role) != XR_LIR_OK ||
        function.module != role.function.module || function.id != role.function.id)
        return XR_LIR_INVALID_ARGUMENT;
    return XR_LIR_OK;
}
