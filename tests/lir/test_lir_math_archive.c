/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lir_math_archive.c - Check archive calls in an ordinary Source program
 *
 * The native table includes unused entries. Count instructions that actually
 * select the generated lerp implementation, then run this same admitted code.
 */
#include "app/cli/xcli_lir.h"
#include "lir/xlir_source.h"
#include "vm/register/xrbc_lir.h"
#include "xir/xxir_builtin_stdlib.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef XR_OS_WINDOWS
#include "base/xwindows_utf8.h"
#endif

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "math archive:%d: %s\n", __LINE__, #expr); \
    exit(1); \
} } while (0)

static XrRbcProgram *bytecode(XrLirLowered *lowered, size_t expected) {
    XrRbcProgram *program = NULL;
    CHECK(xr_rbc_compile(lowered->module, lowered->entry, &program, NULL) == XR_RBC_COMPILE_OK);
    xr_lir_lowered_free(lowered);

    const XrRbcModule *module = xr_rbc_program_view(program);
    CHECK(module);
    size_t calls = 0;
    for (size_t f = 0; f < module->function_count; ++f) {
        const XrRbcFunction *body = &module->functions[f];
        for (size_t pc = 0; pc < body->code_count; ++pc) {
            uint32_t word = body->code[pc];
            if (xr_rbc_word_op(word) != XR_RBC_CALLN) continue;
            uint32_t index = word >> 16;
            CHECK(index < module->native_count);
            if (module->natives[index] == XR_RBC_NATIVE_MATH_LERP) ++calls;
        }
    }
    if (calls != expected)
        fprintf(stderr, "expected %zu archive calls, found %zu\n", expected, calls);
    CHECK(calls == expected);
    return program;
}

static void check_selection(const XrLirSourceRequest *request, const XrXirBuiltinStdlibModule *archive,
                            size_t expected) {
    XrLirLowered lowered = {0};
    XrLirSourceFailure failure = {0};
    CHECK(xr_lir_compile_project_source(request, archive, NULL, NULL, &lowered, &failure) == XR_LIR_SOURCE_OK);
    xr_lir_source_failure_free(&failure);
    xr_rbc_program_destroy(bytecode(&lowered, expected));
}

static void check_fallback(const XrLirSourceRequest *request) {
    check_selection(request, &xray_stdlib_math_interface, 2);
    check_selection(request, NULL, 0);
    XrXirBuiltinStdlibModule altered = xray_stdlib_math_interface;
    altered.producer_target.architecture = altered.producer_target.architecture == XR_TARGET_QUERY_VALUE_ARCH_X86_64
        ? XR_TARGET_QUERY_VALUE_ARCH_AARCH64 : XR_TARGET_QUERY_VALUE_ARCH_X86_64;
    CHECK(xr_xir_target_valid(&altered.producer_target) && !xr_xir_target_is_host(&altered.producer_target));
    check_selection(request, &altered, 0);
    altered = xray_stdlib_math_interface;
    altered.source_fingerprint.bytes[0] ^= 1;
    check_selection(request, &altered, 0);

    altered = xray_stdlib_math_interface;
    const XrXirBuiltinScalarBinding *lerp = NULL;
    for (uint32_t i = 0; i < altered.binding_count; ++i) {
        if (altered.bindings[i].abi == XR_XIR_BUILTIN_F64_TERNARY) {
            CHECK(!lerp);
            lerp = &altered.bindings[i];
        }
    }
    CHECK(lerp);
    const XrXirBuiltinScalarBinding duplicate[] = {*lerp, *lerp};
    altered.binding_count = 2;
    altered.bindings = duplicate;
    check_selection(request, &altered, 0);
}

static int run(int argc, char **argv) {
    CHECK(argc == 4 && strlen(argv[3]) == 1 && argv[3][0] >= '0' && argv[3][0] <= '2');
    size_t expected = (size_t)(argv[3][0] - '0');
    XrCompileResources *resources = NULL;
    XrLirLowered lowered = {0};
    CHECK(xr_cli_lir_compile(argv[1], &resources, &lowered) == 0);
    XrRbcProgram *program = bytecode(&lowered, expected);
    if (expected == 2) {
        XrLirSourceRequest request = {.resources = resources, .entry_path = argv[1], .stdlib_path = argv[2],
                                      .target = XR_XIR_HOST_TARGET, .inline_calls = true};
        check_fallback(&request);
        request.stdlib_path = NULL;
        check_selection(&request, &xray_stdlib_math_interface, expected);
    }
    xr_compile_resources_release(resources);

    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_program_prepare(program, NULL, 0, &execution) == XR_RBC_OK);
    xr_rbc_program_destroy(program);
    XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
    CHECK(outcome && xr_rbc_outcome_status(outcome) == XR_RBC_OK);
    uint64_t bits = 1;
    CHECK(xr_rbc_outcome_bits(outcome, &bits) && !bits);
    xr_rbc_outcome_free(&outcome);
    CHECK(xr_rbc_execution_free(&execution) == XR_OS_IO_OK);
    return 0;
}

#ifdef XR_OS_WINDOWS
int wmain(int argc, wchar_t **wide_argv) {
    XrWinPathStatus status;
    char **argv = xr_win_utf16_arguments(argc, wide_argv, &status);
    CHECK(argv);
    int result = run(argc, argv);
    xr_win_utf8_arguments_free(argc, argv);
    return result;
}
#else
int main(int argc, char **argv) {
    return run(argc, argv);
}
#endif
