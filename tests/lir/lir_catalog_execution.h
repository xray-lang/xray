/* Shared source-to-register-VM and generated-C execution for Catalog fixtures. */
#ifndef XR_TEST_LIR_CATALOG_EXECUTION_H
#define XR_TEST_LIR_CATALOG_EXECUTION_H
#include "base/xfileio.h"
#include "base/xio_policy.h"
#include "base/xmalloc.h"
#include "base/xsha256.h"
#include "lir/xlir_c.h"
#include "lir/xlir_lower.h"
#include "toolchain/xcompiler_session.h"
#include "vm/register/xrbc_lir.h"
#include "runtime/native/xnative_execution.h"
#include "xir/xxir_generic.h"
#include "xir/xxir_library_catalog.h"
#include "xir/xxir_source.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if XR_OS_WINDOWS
#include <fcntl.h>
#include <io.h>
#endif

#define CHECK(test) do { \
    if (!(test)) { fprintf(stderr, "test invariant at %d: %s\n", __LINE__, #test); exit(2); } \
} while (0)

static XrXirStatus source_check(const XrXirCompileContext *context,
    const XrModuleIdentityAuthority *authority, const char *entry, const char *stdlib,
    XrXirLinkageKind kind, const XrXirLibraryCatalog *catalog, const XrXirSourceText *text,
    XrXirSourceResult *source) {
    XrCompilerSession *session = NULL;
    CHECK(xr_compile_session_new(context->resources, &session) == XR_COMPILE_RESOURCE_OK);
    XrXirSourceRequest request = {.session = session, .entry_path = entry, .authority = authority,
        .context = context, .stdlib_path = stdlib, .linkage_kind = kind, .libraries = catalog,
        .target = XR_XIR_HOST_TARGET};
    XrXirSourceFailure failure = {0};
    XrXirSourceDiagnostic diagnostic = {0};
    XrXirStatus status = text
        ? xr_xir_compile_source_check_text(&request, text, source, &diagnostic, &failure)
        : xr_xir_compile_source_check(&request, source, &diagnostic, &failure);
    if (status != XR_XIR_OK)
        fprintf(stderr, "Source status %u at %d:%d: %s\n", (unsigned)status,
            diagnostic.line, diagnostic.column, diagnostic.message);
    xr_xir_compile_source_failure_free(&failure);
    xr_compile_session_free(session);
    return status;
}

typedef bool (*CatalogSiteCheck)(const XrRbcProgram *, const void *);

static int run_vm(const XrLirLowered *lowered, CatalogSiteCheck check_site, const void *expected) {
    XrRbcProgram *program = NULL;
    XrRbcCompileDiagnostic diagnostic = {0};
    XrRbcCompileStatus compile = xr_rbc_compile(lowered->module, lowered->entry, &program, &diagnostic);
    if (compile != XR_RBC_COMPILE_OK) fprintf(stderr, "register compile: %s\n", diagnostic.message);
    CHECK(compile == XR_RBC_COMPILE_OK);
    bool fatal = check_site && check_site(program, expected);
    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_program_prepare(program, NULL, 0, &execution) == XR_RBC_OK);
    xr_rbc_program_destroy(program);
    if (fatal) {
        char *trace = xrt_environment_setting_read("XRAY_BACKTRACE");
        if (trace && !strcmp(trace, "1")) xr_rbc_execution_enable_fatal_trace(execution);
        xrt_environment_setting_release(trace);
    }
    XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
    CHECK(!fatal && outcome && xr_rbc_outcome_status(outcome) == XR_RBC_OK);
    xr_rbc_outcome_free(&outcome);
    CHECK(xr_rbc_execution_free(&execution) == XR_OS_IO_OK);
    return 0;
}

static void emit_native(const XrLirLowered *lowered, XrCompileResources *resources,
    const char *entry, const char *output_path) {
    XrLirCOutput output = {0};
    XrLirCDiagnostic diagnostic = {0};
    XrLirCRequest request = {lowered->module, lowered->entry, resources, entry, NULL};
    XrLirCStatus emitted = xr_lir_emit_c_standalone(&request, &output, &diagnostic);
    if (emitted != XR_LIR_C_OK) fprintf(stderr, "C emission: %s\n", diagnostic.message);
    CHECK(emitted == XR_LIR_C_OK);
    FILE *file = fopen(output_path, "wb");
    CHECK(file && fwrite(output.bytes, 1, output.length, file) == output.length);
    CHECK(fclose(file) == 0);
    xr_lir_c_output_free(&output);
}

static int execute_source_observed(XrXirSourceResult *source, XrCompileResources *resources,
    const char *entry, const char *output, bool vm, bool native,
    CatalogSiteCheck check_site, const void *expected) {
    XrXirArtifact *closed = NULL;
    XrXirDiagnostic diagnostic = {0};
    XrXirStatus specialized = xr_xir_compile_specialize(source->checked, &closed, &diagnostic, NULL);
    if (specialized != XR_XIR_OK) fprintf(stderr, "specialize: %u\n", (unsigned)specialized);
    CHECK(specialized == XR_XIR_OK);
    XrLirLowerRequest request = {closed, source->snapshot, false, true};
    XrLirLowered lowered = {0};
    XrLirLowerFailure failure = {0};
    XrLirStatus lowered_status = xr_lir_lower_program_with_archive(&request, (XrLirLibraryEntry){0}, &lowered,
        &failure);
    if (lowered_status != XR_LIR_OK) fprintf(stderr, "lower: %s\n", failure.diagnostic.message);
    CHECK(lowered_status == XR_LIR_OK);
    xr_lir_lower_failure_free(&failure);
    xr_xir_compile_artifact_free(closed);
    xr_xir_compile_source_result_free(source);
    if (native) emit_native(&lowered, resources, entry, output);
    int result = vm ? run_vm(&lowered, check_site, expected) : 0;
    xr_lir_lowered_free(&lowered);
    return result;
}

static void execute_source(XrXirSourceResult *source, XrCompileResources *resources,
    const char *entry, const char *output, bool vm, bool native) {
    CHECK(execute_source_observed(source, resources, entry, output, vm, native, NULL, NULL) == 0);
}

#endif
