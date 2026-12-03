/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_rbc_package_bindings.c - Typed C calls owned by register code
 */
#include "base/xmalloc.h"
#include "vm/register/xrbc_code_owner.h"
#include "vm/register/xrbc_ctfe.h"
#include <stdio.h>
#include <stdlib.h>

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
    xr_free(program);
}

static TestProgram *package_program(XrRbcCodeLease provider, uint32_t binding, bool initialize) {
    TestProgram *program = xr_calloc(1, sizeof(*program));
    CHECK(program);
    XrRbcPackageI64Entry result[] = {{.bridge = fixture_double, .main_only = true}};
    XrRbcPackageI64Bindings *table = NULL;
    CHECK(xr_rbc_package_i64_bindings_new(result, 1, provider, &table) == XR_RBC_OK);
    result[0] = (XrRbcPackageI64Entry){0};
    size_t count = 0;
    if (initialize)
        CHECK(xr_rbc_encode(&program->words[count++], (XrRbcOperands){.op = XR_RBC_LOADI, .immediate = -21}));
    CHECK(xr_rbc_encode(&program->words[count++],
        (XrRbcOperands){.op = XR_RBC_PACKAGE_CALL_I64, .immediate = binding}));
    CHECK(xr_rbc_encode(&program->words[count++], (XrRbcOperands){.op = XR_RBC_RET}));
    program->entry = (XrRbcFunction){.code = program->words, .code_count = count, .register_count = 1};
    program->module = (XrRbcModule){.functions = &program->entry, .function_count = 1,
        .code_lease = {&program->owner, xr_rbc_code_owner_retain, xr_rbc_code_owner_release}};
    CHECK(xrt_locations_create(NULL, 0, &program->owner.locations) == XRT_LOCATION_OK);
    program->owner.module = &program->module;
    program->owner.functions = &program->entry;
    program->owner.function_count = 1;
    program->owner.package_i64 = table;
    program->owner.retire = retire_code;
    atomic_init(&program->owner.references, 1);
    return program;
}

static void reject(const XrRbcModule *module, XrtLocationOwner *locations) {
    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_module_prepare(module, 0, NULL, 0, locations, &execution) == XR_RBC_INVALID);
    CHECK(!execution);
}

int main(void) {
    PackageProvider provider = {.references = 1};
    XrRbcCodeLease lease = {&provider, provider_retain, provider_release};
    XrRbcPackageI64Bindings *invalid = NULL;
    XrRbcPackageI64Entry invalid_entry = {0};
    CHECK(xr_rbc_package_i64_bindings_new(&invalid_entry, 1, lease, &invalid) == XR_RBC_INVALID);
    CHECK(!invalid && provider.references == 1);

    TestProgram *program = package_program(lease, 1, true);
    reject(&program->module, program->owner.locations);
    xr_rbc_code_owner_release(&program->owner);
    program = package_program(lease, 0, false);
    reject(&program->module, program->owner.locations);
    xr_rbc_code_owner_release(&program->owner);

    program = package_program(lease, 0, true);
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
    CHECK(xr_rbc_module_prepare(&program->module, 0, NULL, 0,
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
    return EXIT_SUCCESS;
}
