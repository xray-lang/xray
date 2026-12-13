/*
 * The command line owns its process and a failed write normally stops it
 * before an outcome exists. For the separate refund check use the real
 * embedded VM API, consume its owned failure and then free the execution.
 * Keep the ordinary CLI for every process-owned comparison.
 */
#define cmd_run matrix_process_run
#include "app/cli/xcmd_run.c"
#undef cmd_run

static int embedded_report(XrRbcOutcome *outcome, XrRbcStatus status) {
    if (status != XR_RBC_OUTPUT_FAILURE) return run_report(outcome, status);
    XrtOutputFailure output;
    const XrtLocationOwner *locations = NULL;
    if (!xr_rbc_outcome_output_failure(outcome, &output, &locations)) return XR_CLI_EXIT_INTERNAL;
    XrtSourceMap map = {.locations=xrt_locations_get(locations, 1),
                        .count=xrt_locations_count(locations)};
    XrValueFormatSink sink = {NULL, run_panic_write};
    return xrt_output_failure_format(&map, output, &sink) ? 74 : XR_CLI_EXIT_INTERNAL;
}

XR_FUNC int cmd_run(const XrCliInvocation *inv) {
    if (!getenv("XR_MATRIX_EMBED")) return matrix_process_run(inv);
    if (!inv || inv->positional_count != 1 || !inv->positionals || inv->passthrough_argc)
        return XR_CLI_EXIT_USAGE;
#if XR_OS_WINDOWS
    if (_setmode(_fileno(stdout), _O_BINARY) == -1 ||
        _setmode(_fileno(stderr), _O_BINARY) == -1) return XR_CLI_EXIT_INTERNAL;
#endif
    const char *path = inv->positionals[0];
    XrCompileResources *resources = NULL;
    XrSourceAuthority *authority = NULL;
    XrLirLowered lowered = {0};
    XrRbcProgram *program = NULL;
    int result = xr_cli_lir_compile_with_report(path, &resources, &lowered, NULL, &authority);
    if (result == XR_CLI_EXIT_OK && (xr_cli_lir_package_function_count(lowered.module) ||
        xr_rbc_compile(lowered.module, lowered.entry, &program, NULL) != XR_RBC_COMPILE_OK))
        result = XR_CLI_EXIT_INTERNAL;
    xr_source_authority_close(authority);
    xr_lir_lowered_free(&lowered);
    xr_compile_resources_release(resources);
    if (result != XR_CLI_EXIT_OK) {
        xr_rbc_program_destroy(program);
        return result;
    }
    XrRbcExecution *execution = NULL;
    XrRbcStatus status = xr_rbc_program_prepare(program, NULL, 0, &execution);
    XrRbcOutcome *outcome = status == XR_RBC_OK ? xr_rbc_execution_run(execution) : NULL;
    if (outcome) status = xr_rbc_outcome_status(outcome);
    XrOsIoStatus retired = xr_rbc_execution_free(&execution);
    xr_rbc_program_destroy(program);
    result = outcome ? embedded_report(outcome, status) : XR_CLI_EXIT_INTERNAL;
    xr_rbc_outcome_free(&outcome);
    return retired == XR_OS_IO_OK ? result : XR_CLI_EXIT_INTERNAL;
}
