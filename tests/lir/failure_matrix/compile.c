/* A guest entered through a host, including a synchronous callback, needs
 * non-fast code even when its executable owns the process. Keep compilation
 * and all checks in the real CLI, selecting its existing source request
 * boundary only in this test target. */
#include "base/xchecks.h"
#include "lir/xlir_source.h"
#include <stdlib.h>

static XrLirSourceStatus matrix_compile(const XrLirSourceRequest *request,
    const XrXirBuiltinStdlibModule *archive, const struct XrNativePackagePlan *project,
    XrLirSuspendReport *report, XrLirLowered *output, XrLirSourceFailure *failure) {
    XrLirSourceRequest selected = *request;
    if (getenv("XR_MATRIX_EMBED") || getenv("XR_MATRIX_CALLBACK")) selected.process_root = false;
    XrLirSourceStatus status = xr_lir_compile_project_source(&selected, archive, project, report, output, failure);
    if (status == XR_LIR_SOURCE_OK && !selected.process_root) {
        /* The synthetic startup wrapper itself has no recovery label. Check
         * every lowered body, including its guest entry and initializers. */
        bool recovered = false;
        for (uint32_t i = 0; i < xr_lir_function_count(output->module); ++i) {
            XrLirFunction id = {0};
            XrLirFunctionView body = {0};
            XR_CHECK(xr_lir_function_at(output->module, i, &id) == XR_LIR_OK &&
                xr_lir_function_view(output->module, id, &body) == XR_LIR_OK &&
                !body.fast && !body.rooted, "no process-only code in a matrix host");
            recovered |= body.recovered;
        }
        XR_CHECK(recovered, "a matrix host must receive recovered guest code");
    }
    return status;
}

#define xr_lir_compile_project_source matrix_compile
#include "app/cli/xcli_lir.c"
#undef xr_lir_compile_project_source
