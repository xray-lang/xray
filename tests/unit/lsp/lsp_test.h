/* xray - Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License.
 *
 * lsp_test.h - Start of a test program and the two counting allocators
 *
 * KEY CONCEPT:
 *   Everything a compiler ledger pays for goes through `runtime_*`, every JSON
 *   value through `lsp_json_*`. Both count what lives and can refuse one call.
 */
#ifndef LSP_TEST_H
#define LSP_TEST_H
#include "api/xsource_compile.h"
#include "types/xcompile_memory.h"
#if XR_OS_WINDOWS
#include "base/xwindows_utf8.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)
#include "xir_sdk_resource_test.h"
#include "json_faults.h"

static inline void test_all_released(void) {
    CHECK(!runtime_live && !runtime_bytes && !lsp_json_live && !lsp_json_bytes);
}
/* A ledger with the limits of the real server. */
static inline XrCompileResources *test_ledger(void) {
    (void)sdk_fixture_malloc; (void)sdk_fixture_free; (void)sdk_unlimited; (void)sdk_stats;
    XrCompileResourceLimits limits = xr_source_compile_default_resource_limits();
    return sdk_ledger(&limits);
}
#if XR_OS_WINDOWS
#define TEST_MAIN(run) int wmain(int argc, wchar_t **wide) { \
    XrWinPathStatus status; \
    char **argv = xr_win_utf16_arguments(argc, wide, &status); \
    CHECK(argv); \
    int result = run(argc, argv); \
    xr_win_utf8_arguments_free(argc, argv); \
    return result; \
}
#else
#define TEST_MAIN(run) int main(int argc, char **argv) { return run(argc, argv); }
#endif
#endif // LSP_TEST_H
