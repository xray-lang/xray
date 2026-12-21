/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xcmd_run.c - Owned LIR and register VM execution for run
 *
 * KEY CONCEPT:
 *   Project authority and frontend owners retire before the register program
 *   executes. The result owns every failure it can report after execution.
 */
#include "xcli.h"
#include "xcli_lir.h"
#include "xcli_vm_package.h"
#include "api/xsource_authority.h"
#include "os/os_proc.h"
#include "vm/register/xrbc_lir.h"
#include "vm/register/xrbc_process.h"
#include "shared/xr_value_format_core.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if XR_OS_WINDOWS
#include <fcntl.h>
#include <io.h>
#endif

static int run_report(XrRbcOutcome *outcome, XrRbcStatus status) {
    if (status == XR_RBC_OK) return XR_CLI_EXIT_OK;
    if (status == XR_RBC_CLEANUP_DOUBLE_FAILURE) {
        const XrtLocationOwner *locations = NULL;
        const XrtExecutionFailure *failure = xr_rbc_outcome_cleanup_failure(outcome, &locations);
        xrt_execution_cleanup_failure_report(locations, failure);
        return 70;
    }
    const XrtLocationOwner *locations;
    const XrtErrorSnapshot *error=xr_rbc_outcome_uncaught_error(outcome);
    const XrtDeadlockReport *deadlock=xr_rbc_outcome_deadlock(outcome);
    if (error) {
        if (!xrt_uncaught_error_report(error)) fputs("XR_RUN_6005: cannot render uncaught error\n",stderr);
    } else if (deadlock) {
        if (!xrt_deadlock_report(deadlock)) fputs("XR_RUN_6005: cannot render deadlock\n",stderr);
    } else {
        XrXirValueStatus value_status;
        uint32_t source_id;
        if (xr_rbc_outcome_value_failure(outcome, &value_status, &source_id, &locations)) {
            uint32_t close_id = xr_rbc_outcome_directory_close_source(outcome);
            xrt_value_failure_report_with_directory_close(value_status,
                xrt_locations_get(locations, source_id), xrt_locations_get(locations, close_id));
        } else fprintf(stderr, "register VM execution failed (%u)\n", (unsigned)status);
    }
    return XR_CLI_EXIT_FAIL;
}

/* Take the target opt-in from the exact package that admitted the source. */
static bool run_native_package_allowed(const XrSourceAuthority *authority, XrCompileResources *resources,
    const XrLirModule *module, const char *input, const XrNativePackagePlan **admitted) {
    if (!xr_cli_lir_package_function_count(module)) return true;
    const XrProject *project = xr_source_authority_project(authority);
    const XrNativePackagePlan *package = project ? project->native_plan : NULL;
    XrOsIoPolicy policy = xr_compile_io_policy(resources);
    if (!package || !package->valid || !xr_native_package_plan_uses_policy(package, &policy)) {
        fprintf(stderr, "%s: package C call requires its verified project authority\n", input);
        return false;
    }
    XrNativeVmPolicy vm = package->vm_policy;
    for (uint32_t i = 0; i < package->target_count; ++i) {
        const XrNativeTargetPlan *target = &package->targets[i];
        if (!strcmp(target->triple, XTC_BUILD_HOST_TARGET)) {
            vm = target->vm_policy;
            break;
        }
    }
    if (vm == XR_NATIVE_VM_VERIFIED_DYNAMIC) {
        *admitted = package;
        return true;
    }
    fprintf(stderr, "%s: native package VM policy for %s is unsupported\n", input, XTC_BUILD_HOST_TARGET);
    return false;
}

XR_FUNC int cmd_run(const XrCliInvocation *inv) {
    if (!inv) return XR_CLI_EXIT_INTERNAL;
#if XR_OS_WINDOWS
    if (_setmode(_fileno(stdout), _O_BINARY) == -1 ||
        _setmode(_fileno(stderr), _O_BINARY) == -1) return XR_CLI_EXIT_INTERNAL;
#endif
    if (inv->positional_count != 1 || !inv->positionals) {
        xr_cli_error("run", "one source file is required");
        return XR_CLI_EXIT_USAGE;
    }
    const char *input = inv->positionals[0];
    size_t length = input ? strlen(input) : 0;
    if (length <= 3 || strcmp(input + length - 3, ".xr")) {
        xr_cli_error("run", "an exact .xr source path is required");
        return XR_CLI_EXIT_FAIL;
    }
    if (xr_cli_opt_bool(&inv->options, "sandbox")) {
        xr_cli_error("run", "sandbox execution is temporarily unavailable");
        return XR_CLI_EXIT_FAIL;
    }
    XrCompileResources *resources = NULL;
    XrLirLowered lowered = {0};
    XrSourceAuthority *authority = NULL;
    const XrNativePackagePlan *package = NULL;
    int result = xr_cli_lir_compile_with_report(input, &resources, &lowered, NULL, &authority);
    if (result == XR_CLI_EXIT_OK && !run_native_package_allowed(authority, resources, lowered.module, input, &package))
        result = XR_CLI_EXIT_FAIL;
    XrRbcProgram *program = NULL;
    if (result == XR_CLI_EXIT_OK) {
        XrRbcCompileDiagnostic diagnostic = {0};
        XrCliNativeOptions native = {.module = lowered.module, .package = package};
        const XrNativeUnit *package_image = NULL;
        xr_native_package_scalar_source(package, &package_image);
        XrRbcCompileStatus status = package_image
            ? xr_cli_lir_compile_vm_package(resources, &native, lowered.entry, &program, &diagnostic)
            : xr_rbc_compile(lowered.module, lowered.entry, &program, &diagnostic);
        if (status != XR_RBC_COMPILE_OK) {
            fprintf(stderr, "%s:%u:%u: %s\n", diagnostic.path[0] ? diagnostic.path : input,
                diagnostic.line, diagnostic.column, diagnostic.message);
            result = XR_CLI_EXIT_FAIL;
        }
    }
    xr_source_authority_close(authority);
    xr_lir_lowered_free(&lowered);
    xr_compile_resources_release(resources);
    /* Preparation moves the admitted value code into its execution image. */
    const bool host_text = xr_rbc_program_receives_text_result(program);
    if (result == XR_CLI_EXIT_OK) {
        /* Never a null vector: the program has these arguments, even none. */
        static char *const no_arguments[] = {NULL};
        xr_os_program_arguments_set(inv->program_argc, inv->program_argv ? inv->program_argv : no_arguments);
        XrRbcExecution *execution = NULL;
        XrRbcStatus status = xr_rbc_program_prepare(program, NULL, 0, &execution);
        const char *backtrace=getenv("XRAY_BACKTRACE");
        if (status==XR_RBC_OK && backtrace && !strcmp(backtrace,"1")) xr_rbc_execution_enable_fatal_trace(execution);
        XrRbcOutcome *outcome = status == XR_RBC_OK ?
            xr_rbc_execution_run_process_owned(execution, host_text) : NULL;
        if (status == XR_RBC_OK) status = xr_rbc_outcome_status(outcome);
        XrOsIoStatus retired = xr_rbc_execution_free(&execution);
        xr_rbc_program_destroy(program);
        program = NULL;
        result = run_report(outcome, status);
        xr_rbc_outcome_free(&outcome);
        if (retired != XR_OS_IO_OK) {
            if (result == XR_CLI_EXIT_OK) {
                fprintf(stderr, "register VM retirement failed (%u)\n", (unsigned)retired);
                result = XR_CLI_EXIT_FAIL;
            }
            /* The execution still owns the exact handle at process exit. */
            _Exit(result);
        }
    }
    xr_rbc_program_destroy(program);
    return result;
}
