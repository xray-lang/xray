/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_host_control.c - The bytecode of a program under a host that controls it
 */
#include "lir_host_control.h"
#include "lir/xlir_source.h"
#include "vm/register/xrbc_lir.h"

static XrXirValueStatus run_bytecode(const char *path, const char *stdlib_path,
    const XrtHostExecutionControl *control) {
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, false};
    XrCompileResources *resources = NULL;
    CHECK(xr_compile_resources_new(&limits, &resources) == XR_COMPILE_RESOURCE_OK);
    XrModuleIdentityAuthority authority = {0};
    char *root = NULL;
    CHECK(xr_compile_module_identity_script_authority_from_source(resources, path, &authority, &root) == XR_MODULE_OK);
    const XrLirSourceRequest source = {resources, path, stdlib_path, false, &authority, NULL, XR_XIR_HOST_TARGET, false, XR_OVERFLOW_CHECKS_OFF};
    XrLirSourceFailure failure = {0};
    XrLirLowered lowered = {0};
    CHECK(xr_lir_compile_project_source(&source, NULL, NULL, NULL, &lowered, &failure) == XR_LIR_SOURCE_OK);
    XrRbcProgram *program = NULL;
    CHECK(xr_rbc_compile(lowered.module, lowered.entry, &program, NULL) == XR_RBC_COMPILE_OK);
    xr_lir_source_failure_free(&failure);
    xr_lir_lowered_free(&lowered);
    xr_compile_resources_free(root);
    xr_compile_resources_release(resources);

    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_program_prepare(program, NULL, 0, &execution) == XR_RBC_OK);
    XrRbcOutcome *outcome = xr_rbc_execution_run_controlled(execution, control);
    CHECK(outcome);
    uint64_t bits = 1;
    XrXirValueStatus result = XR_XIR_VALUE_OK;
    if (xr_rbc_outcome_status(outcome) == XR_RBC_OK) {
        CHECK(xr_rbc_outcome_bits(outcome, &bits) && bits == 0);
    } else {
        uint32_t source_id = 0;
        const XrtLocationOwner *locations = NULL;
        CHECK(!xr_rbc_outcome_bits(outcome, &bits));
        CHECK(xr_rbc_outcome_value_failure(outcome, &result, &source_id, &locations));
        xrt_value_failure_report(result, xrt_locations_get(locations, source_id));
    }
    CHECK(xr_rbc_execution_free(&execution) == XR_OS_IO_OK && !execution);
    xr_rbc_outcome_free(&outcome);
    xr_rbc_program_destroy(program);
    return result;
}

int main(int argc, char **argv) {
    return run_host_control(argc, argv, run_bytecode);
}
