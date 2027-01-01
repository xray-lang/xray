/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_rbc_package_bindings.c - Typed C calls owned by register code
 */
#include "api/xsource_authority.h"
#include "api/xsource_compile.h"
#include "base/xmalloc.h"
#include "lir/xlir_source.h"
#include "vm/register/xrbc_code_owner.h"
#include "vm/register/xrbc_ctfe.h"
#include "vm/register/xrbc_lir.h"
#include "rbc_support.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); exit(EXIT_FAILURE); } \
} while (0)

int64_t fixture_double(int64_t value);

typedef struct PackageProvider {
    size_t references;
    bool removed;
} PackageProvider;

static bool provider_retain(void *context) {
    PackageProvider *provider = context;
    if (!provider->references) return false;
    ++provider->references;
    return true;
}

static void provider_release(void *context) {
    PackageProvider *provider = context;
    CHECK(provider->references);
    if (!--provider->references) provider->removed = true;
}

typedef struct TestProgram {
    XrRbcCodeOwner owner;
    XrRbcModule module;
    XrRbcFunction entry;
    uint32_t words[3];
} TestProgram;

static void retire_code(XrRbcCodeOwner *code) {
    TestProgram *program = (TestProgram *)code;
    xr_rbc_package_i64_bindings_free(code->package_i64);
    xrt_locations_release(code->locations);
    xr_rbc_entries_free(code->function_entries);
    xr_free(program);
}

static TestProgram *package_program(XrRbcCodeLease provider, uint32_t binding, bool initialize, bool pinned) {
    TestProgram *program = xr_calloc(1, sizeof(*program));
    CHECK(program);
    XrRbcPackageI64Entry result[] = {{.bridge = fixture_double, .main_only = !pinned, .pinned_only = pinned}};
    XrRbcPackageI64Bindings *table = NULL;
    CHECK(xr_rbc_package_i64_bindings_new(result, 1, provider, &table) == XR_RBC_OK);
    result[0] = (XrRbcPackageI64Entry){0};
    size_t count = 0;
    if (initialize)
        CHECK(xr_rbc_encode(&program->words[count++], (XrRbcOperands){.op = XR_RBC_LOADI, .immediate = -21}));
    CHECK(xr_rbc_encode(&program->words[count++],
        (XrRbcOperands){.op = XR_RBC_PACKAGE_CALL_I64, .immediate = binding}));
    CHECK(xr_rbc_encode(&program->words[count++], (XrRbcOperands){.op = XR_RBC_RET}));
    program->entry = (XrRbcFunction){.code = program->words, .code_count = count, .register_count = 1, .main_only = true};
    program->module = (XrRbcModule){.functions = &program->entry, .function_count = 1,
        .code_lease = {&program->owner, xr_rbc_code_owner_retain, xr_rbc_code_owner_release}};
    CHECK(xrt_locations_create(NULL, 0, &program->owner.locations) == XRT_LOCATION_OK);
    program->owner.module = &program->module;
    program->owner.functions = &program->entry;
    program->owner.function_count = 1;
    program->owner.package_i64 = table;
    program->owner.retire = retire_code;
    atomic_init(&program->owner.references, 1);
    CHECK(xr_rbc_entries_new(&program->module, &program->owner.function_entries) == XR_RBC_OK);
    return program;
}

static void reject(const XrRbcModule *module, XrtLocationOwner *locations) {
    XrRbcExecution *execution = NULL;
    CHECK(rbc_module_prepare(module, 0, NULL, 0, locations, &execution) == XR_RBC_INVALID);
    CHECK(!execution);
}

static void check_raw_package(void) {
    PackageProvider provider = {.references = 1};
    XrRbcCodeLease lease = {&provider, provider_retain, provider_release};
    XrRbcPackageI64Bindings *invalid = NULL;
    XrRbcPackageI64Entry invalid_entry = {0};
    CHECK(xr_rbc_package_i64_bindings_new(&invalid_entry, 1, lease, &invalid) == XR_RBC_INVALID);
    CHECK(!invalid && provider.references == 1);

    TestProgram *program = package_program(lease, 1, true, false);
    reject(&program->module, program->owner.locations);
    xr_rbc_code_owner_release(&program->owner);
    program = package_program(lease, 0, false, false);
    reject(&program->module, program->owner.locations);
    xr_rbc_code_owner_release(&program->owner);

    program = package_program(lease, 0, true, false);
    XrRbcCtfeRequest ctfe = {.functions = &program->entry, .function_count = 1,
        .locations = program->owner.locations, .code_words = 3, .memory_bytes = 4096, .fuel = 10};
    XrRbcCtfeOutcome ctfe_result = {0};
    CHECK(xr_rbc_ctfe_evaluate(&ctfe, &ctfe_result) == XR_RBC_CTFE_UNSUPPORTED);
    CHECK(!ctfe_result.bits);
    xr_rbc_ctfe_outcome_free(&ctfe_result);
    XrRbcModule raw = program->module;
    raw.code_lease = (XrRbcCodeLease){0};
    reject(&raw, program->owner.locations);
    XrRbcFunction foreign_function = program->entry;
    raw = program->module;
    raw.functions = &foreign_function;
    reject(&raw, program->owner.locations);
    XrtLocationOwner *foreign_locations = NULL;
    CHECK(xrt_locations_create(NULL, 0, &foreign_locations) == XRT_LOCATION_OK);
    reject(&program->module, foreign_locations);
    xrt_locations_release(foreign_locations);

    XrRbcExecution *execution = NULL;
    CHECK(rbc_module_prepare(&program->module, 0, NULL, 0,
        program->owner.locations, &execution) == XR_RBC_OK);
    provider_release(&provider);
    xr_rbc_code_owner_release(&program->owner);
    CHECK(provider.references == 1 && !provider.removed);
    XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
    uint64_t bits = 0;
    CHECK(xr_rbc_outcome_status(outcome) == XR_RBC_OK &&
        xr_rbc_outcome_bits(outcome, &bits) && bits == (uint64_t)(-42));
    CHECK(xr_rbc_execution_free(&execution) == XR_OS_IO_OK && !execution);
    CHECK(!provider.references && provider.removed);
    xr_rbc_outcome_free(&outcome);

    /* A binding for a pinned-thread function also runs on the main thread. */
    PackageProvider pinned_provider = {.references = 1};
    program = package_program((XrRbcCodeLease){&pinned_provider, provider_retain, provider_release}, 0, true, true);
    CHECK(rbc_module_prepare(&program->module, 0, NULL, 0,
        program->owner.locations, &execution) == XR_RBC_OK);
    provider_release(&pinned_provider);
    xr_rbc_code_owner_release(&program->owner);
    outcome = xr_rbc_execution_run(execution);
    bits = 0;
    CHECK(xr_rbc_outcome_status(outcome) == XR_RBC_OK &&
        xr_rbc_outcome_bits(outcome, &bits) && bits == (uint64_t)(-42));
    CHECK(xr_rbc_execution_free(&execution) == XR_OS_IO_OK && !execution);
    CHECK(!pinned_provider.references && pinned_provider.removed);
    xr_rbc_outcome_free(&outcome);
}

static XrLirLowered compile_project(const char *path) {
    XrCompileResources *resources = NULL;
    const XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, false};
    CHECK(xr_compile_resources_new(&limits, &resources) == XR_COMPILE_RESOURCE_OK);
    XrSourceAuthority *authority = NULL;
    const XrXirCompileContext context = {resources, xr_xir_compile_default_limits()};
    const XrTomlParseLimits manifest_limits = xr_source_compile_default_manifest_limits();
    XrManifestDiagnostic manifest = {0};
    if (xr_source_authority_open(&context, path, NULL, &manifest_limits, &authority, &manifest) != XR_MANIFEST_OK) {
        fprintf(stderr, "%s\n", manifest.message);
        exit(EXIT_FAILURE);
    }
    const XrProject *project = xr_source_authority_project(authority);
    const XrNativePackagePlan *package = project ? project->native_plan : NULL;
    CHECK(package && package->valid && package->vm_policy == XR_NATIVE_VM_VERIFIED_DYNAMIC);
    XrLirSourceRequest request = {.resources = resources, .entry_path = path, .optimize = true,
        .authority = xr_source_authority_entry(authority), .lockfile = xr_source_authority_lockfile(authority),
        .target = xr_xir_target_host(), .inline_calls = true};
    XrLirLowered lowered = {0};
    XrLirSourceFailure failure = {0};
    if (xr_lir_compile_project_source(&request, NULL, package, NULL, &lowered, &failure) != XR_LIR_SOURCE_OK) {
        fprintf(stderr, "cannot lower package fixture (%u): %s %s\n",
            (unsigned)failure.stage, failure.source.message, failure.lower.diagnostic.message);
        exit(EXIT_FAILURE);
    }
    xr_lir_source_failure_free(&failure);
    xr_source_authority_close(authority);
    xr_compile_resources_release(resources);
    return lowered;
}

static XrRbcLirPackageI64Symbol checked_symbol(const XrLirModule *input) {
    const char name[] = "fixture_double";
    for (uint32_t i = 0; i < xr_lir_function_count(input); ++i) {
        XrLirFunction declaration;
        XrLirFunctionView view;
        CHECK(xr_lir_function_at(input, i, &declaration) == XR_LIR_OK);
        CHECK(xr_lir_function_view(input, declaration, &view) == XR_LIR_OK);
        if (view.extern_kind != XR_LIR_EXTERN_PACKAGE_C_I64) continue;
        CHECK(view.main_only && view.package_blocks && view.name_length == sizeof(name) - 1 &&
            !memcmp(view.name, name, sizeof(name) - 1));
        return (XrRbcLirPackageI64Symbol){declaration, view.name, view.name_length, fixture_double};
    }
    CHECK(false);
    return (XrRbcLirPackageI64Symbol){0};
}

static void check_checked_package(const char *path) {
    XrLirLowered lowered = compile_project(path), other = compile_project(path);
    XrRbcProgram *program = NULL, *alternate = NULL;
    XrRbcCompileDiagnostic diagnostic = {0};
    CHECK(xr_rbc_compile(lowered.module, lowered.entry, &program, &diagnostic) == XR_RBC_COMPILE_UNSUPPORTED);
    CHECK(!program && !strcmp(diagnostic.message, "package C call has no verified VM binding"));
    PackageProvider provider = {.references = 1}, substitute = {.references = 1};
    XrRbcLirPackageI64Symbol actual = checked_symbol(lowered.module), offered = checked_symbol(other.module);
    XrRbcLirPackageI64Provider bindings = {&offered, 1, {&provider, provider_retain, provider_release}};
    CHECK(xr_rbc_compile_with_package_i64(lowered.module, lowered.entry, &bindings,
        &program, &diagnostic) == XR_RBC_COMPILE_INVALID);
    CHECK(!program && provider.references == 1);
    offered = actual;
    offered.symbol = "fixture_other!";
    CHECK(xr_rbc_compile_with_package_i64(lowered.module, lowered.entry, &bindings,
        &program, &diagnostic) == XR_RBC_COMPILE_INVALID);
    CHECK(!program && provider.references == 1);
    offered = actual;
    CHECK(xr_rbc_compile_with_package_i64(lowered.module, lowered.entry, &bindings,
        &program, &diagnostic) == XR_RBC_COMPILE_OK);
    bindings.lease.owner = &substitute;
    CHECK(xr_rbc_compile_with_package_i64(lowered.module, lowered.entry, &bindings,
        &alternate, &diagnostic) == XR_RBC_COMPILE_OK);
    xr_lir_lowered_free(&other);
    xr_lir_lowered_free(&lowered);
    offered = (XrRbcLirPackageI64Symbol){0};
    CHECK(provider.references == 2 && substitute.references == 2);

    const XrRbcModule *module = xr_rbc_program_view(program);
    CHECK(module->functions[0].main_only);
    XrtLocationOwner *locations = xr_rbc_program_locations(program);
    XrRbcModule forged = *module;
    forged.code_lease = xr_rbc_program_view(alternate)->code_lease;
    reject(&forged, locations);
    xr_rbc_program_destroy(alternate);
    provider_release(&substitute);
    CHECK(substitute.removed && !provider.removed);
    const XrRbcPackageI64Entry *entry = xr_rbc_package_i64_binding(xr_rbc_module_code_owner(module), 0);
    CHECK(entry && entry->main_only && entry->blocks && entry->bridge == fixture_double);

    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_program_prepare(program, NULL, 0, &execution) == XR_RBC_OK);
    xr_rbc_program_destroy(program);
    provider_release(&provider);
    CHECK(provider.references == 1 && !provider.removed);
    XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
    CHECK(xr_rbc_outcome_status(outcome) == XR_RBC_OK);
    CHECK(xr_rbc_execution_free(&execution) == XR_OS_IO_OK && provider.removed);
    xr_rbc_outcome_free(&outcome);
}

int main(int argc, char **argv) {
    CHECK(argc == 1 || argc == 2);
    if (argc == 2) check_checked_package(argv[1]);
    else check_raw_package();
    return EXIT_SUCCESS;
}
