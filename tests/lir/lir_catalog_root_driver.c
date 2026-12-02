/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_catalog_root_driver.c - Execute a Checked stdlib dependency selected by its root
 */
#include "base/xfileio.h"
#include "base/xio_policy.h"
#include "base/xmalloc.h"
#include "base/xsha256.h"
#include "lir/xlir_c.h"
#include "lir/xlir_lower.h"
#include "toolchain/xcompiler_session.h"
#include "vm/register/xrbc_lir.h"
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

static XrXirLibraryCatalog *provider_catalog(const XrXirCompileContext *context,
    const char *physical, const char *bound, const char *entry, const char *fixture, bool transitive) {
    XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_STDLIB, "time", physical};
    XrXirSourceResult source = {0};
    size_t length = 0;
    char *bytes = xr_file_read_all(fixture, "rb", &length);
    CHECK(bytes);
    XrXirSourceText text = {"time/catalog_count.xr", bytes, length};
    CHECK(source_check(context, &authority, entry, physical, XR_XIR_LIBRARY, NULL, &text, &source) == XR_XIR_OK);
    xr_free(bytes);
    const XrXirModule *module = xr_xir_compile_artifact_module(source.checked);
    const char *logical[] = {"time/catalog_count.xr", "time/catalog_leaf.xr"};
    size_t count = transitive ? 2 : 1;
    CHECK(module && module->declarations && module->declarations->module_count == count);
    XrXirLibraryModuleInput bindings[2] = {0};
    XrModuleIdentityAuthority binding_authority = {XR_MODULE_IDENTITY_STDLIB, "time", bound};
    for (size_t i = 0; i < count; ++i) {
        char *canonical = NULL;
        CHECK(xr_compile_module_identity_from_logical(context->resources, &authority, logical[i],
            &canonical) == XR_MODULE_OK);
        for (size_t ordinal = 0; ordinal < count; ++ordinal) {
            const XrXirSourceModule *actual = &module->declarations->modules[ordinal];
            if (actual->name_length == strlen(canonical) &&
                !memcmp(actual->name, canonical, actual->name_length))
                bindings[ordinal] = (XrXirLibraryModuleInput){binding_authority, logical[i]};
        }
        xr_compile_resources_free(canonical);
    }
    for (size_t i = 0; i < count; ++i) CHECK(bindings[i].logical_path);
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(source.checked, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_source_result_free(&source);
    XrXirLibraryInput input = {.packet = packet.bytes, .length = packet.length,
        .modules = bindings, .module_count = count};
    xr_sha256(packet.bytes, packet.length, input.sha256);
    XrXirLibraryCatalog *catalog = NULL;
    XrXirStatus status = xr_xir_compile_library_catalog_new_v2(context, &input, 1, &catalog);
    if (status != XR_XIR_OK) fprintf(stderr, "catalog: %u\n", (unsigned)status);
    CHECK(status == XR_XIR_OK);
    xr_xir_compile_checked_packet_free(&packet);
    size_t published = 0;
    const XrModuleResourceBinding *resources = xr_xir_compile_library_catalog_resources_v2(catalog, &published);
    CHECK(published == count && resources);
    for (size_t i = 0; i < count; ++i)
        CHECK(resources[i].checked && !strcmp(resources[i].authority.physical_root, bound));
    if (transitive) {
        size_t root_ordinal = !strcmp(resources[0].logical_path, logical[0]) ? 0 : 1;
        CHECK(resources[root_ordinal].dependency_count == 1 &&
            resources[root_ordinal].dependencies[0] == &resources[1 - root_ordinal]);
    }
    return catalog;
}

static void run_vm(const XrLirLowered *lowered) {
    XrRbcProgram *program = NULL;
    XrRbcCompileDiagnostic diagnostic = {0};
    XrRbcCompileStatus compile = xr_rbc_compile(lowered->module, lowered->entry, &program, &diagnostic);
    if (compile != XR_RBC_COMPILE_OK) fprintf(stderr, "register compile: %s\n", diagnostic.message);
    CHECK(compile == XR_RBC_COMPILE_OK);
    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_program_prepare(program, NULL, 0, &execution) == XR_RBC_OK);
    xr_rbc_program_destroy(program);
    XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
    CHECK(outcome && xr_rbc_outcome_status(outcome) == XR_RBC_OK);
    xr_rbc_outcome_free(&outcome);
    CHECK(xr_rbc_execution_free(&execution) == XR_OS_IO_OK);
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

int main(int argc, char **argv) {
    CHECK(argc == 10 || (argc == 11 && !strcmp(argv[10], "transitive")));
    bool both = !strcmp(argv[1], "both");
    bool vm = both || !strcmp(argv[1], "vm");
    bool native = both || !strcmp(argv[1], "native");
    CHECK(vm || native);
    bool disk = !strcmp(argv[2], "disk");
    bool slash = !strcmp(argv[2], "slash");
    CHECK(disk || slash || !strcmp(argv[2], "native"));
#if XR_OS_WINDOWS
    CHECK(_setmode(_fileno(stdout), _O_BINARY) >= 0);
    CHECK(_setmode(_fileno(stderr), _O_BINARY) >= 0);
#endif
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, true};
    XrXirCompileContext context = {0};
    context.limits = xr_xir_compile_default_limits();
    CHECK(xr_compile_resources_new(&limits, &context.resources) == XR_COMPILE_RESOURCE_OK);

    XrOsIoPolicy policy = xr_compile_io_policy(context.resources);
    char *physical = NULL;
    CHECK(xr_realpath_owned(&policy, argv[3], &physical) == XR_OS_IO_OK);
    char bound[4096];
    size_t length = strlen(physical);
    CHECK(length < sizeof(bound));
    memcpy(bound, physical, length + 1);
    if (slash) for (size_t i = 0; i < length; ++i)
        if (bound[i] == '\\') bound[i] = '/';
#if XR_OS_WINDOWS
    if (slash) CHECK(strcmp(physical, bound) != 0);
#endif

    XrXirLibraryCatalog *catalog = disk ? NULL :
        provider_catalog(&context, physical, bound, argv[4], argv[9], argc == 11);
    char *root = NULL;
    CHECK(xr_realpath_owned(&policy, argv[5], &root) == XR_OS_IO_OK);
    XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_SCRIPT, NULL, root};
    XrXirSourceResult source = {0};
    XrXirStatus status = source_check(&context, &authority, argv[6], argv[7], XR_XIR_PROGRAM,
        catalog, NULL, &source);
    xr_xir_compile_library_catalog_free(catalog);
    xr_compile_resources_free(physical);
    xr_compile_resources_free(root);
    if (status != XR_XIR_OK) {
        CHECK(!source.checked && !source.snapshot);
        xr_compile_resources_release(context.resources);
        return 1;
    }
    XrXirArtifact *closed = NULL;
    XrXirDiagnostic diagnostic = {0};
    XrXirStatus specialized = xr_xir_compile_specialize(source.checked, &closed, &diagnostic, NULL);
    if (specialized != XR_XIR_OK) fprintf(stderr, "specialize: %u\n", (unsigned)specialized);
    CHECK(specialized == XR_XIR_OK);
    XrLirLowerRequest request = {closed, source.snapshot, false, true};
    XrLirLowered lowered = {0};
    XrLirLowerFailure failure = {0};
    XrLirStatus lowered_status = xr_lir_lower_program_checked(&request, &lowered, &failure);
    if (lowered_status != XR_LIR_OK) fprintf(stderr, "lower: %s\n", failure.diagnostic.message);
    CHECK(lowered_status == XR_LIR_OK);
    xr_lir_lower_failure_free(&failure);
    xr_xir_compile_artifact_free(closed);
    xr_xir_compile_source_result_free(&source);
    if (native) emit_native(&lowered, context.resources, argv[6], argv[8]);
    if (vm) run_vm(&lowered);
    xr_lir_lowered_free(&lowered);
    xr_compile_resources_release(context.resources);
    return 0;
}
