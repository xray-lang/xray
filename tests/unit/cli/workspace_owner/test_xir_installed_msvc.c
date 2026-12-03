/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 * test_xir_installed_msvc.c - Exercise leased installed MSVC and linker inputs
 */
#include "app/toolchain/xtc_host_toolchain.h"
#include "app/toolchain/xtc_xir_file_lease.h"
#include "app/toolchain/xtc_xir_workspace.h"
#include "base/xfileio.h"
#include "base/xwindows_utf8.h"
#include "os/os_fs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "line %d: %s (Windows error %lu)\n", __LINE__, #condition, GetLastError()); \
    exit(1); \
} } while (0)

static void run_tool(XrCompileResources *resources, const XtcHostToolchainView *host,
    const char *cwd, const char *const args[]) {
    XrProcessSpec spec;
    xtc_process_spec_init(&spec, args[0], 30000);
    spec.environment_source = XTC_PROCESS_ENV_EXPLICIT;
    spec.cwd = cwd;
    spec.env_count = 4;
    spec.env_keys[0] = "SystemRoot";
    spec.env_values[0] = host->msvc.system_root;
    spec.env_keys[1] = "TEMP";
    spec.env_values[1] = cwd;
    spec.env_keys[2] = "TMP";
    spec.env_values[2] = cwd;
    spec.env_keys[3] = "VSLANG";
    spec.env_values[3] = "1033";
    for (size_t i = 1; args[i]; ++i) {
        CHECK(i + 1 < XTC_PROCESS_MAX_ARGS);
        spec.argv[i] = args[i];
    }
    XrToolchainProcess *process = NULL;
    CHECK(xtc_process_prepare(resources, &spec, &process) == XTC_PROCESS_OK);
    XrProcessResult result = {0};
    XrProcessDiagnostic diagnostic = {0};
    XrProcessStatus status = xtc_process_run(process, NULL, NULL, &result, &diagnostic);
    if (status != XTC_PROCESS_OK || result.exit_code) {
        if (result.stdout_bytes.length) fwrite(result.stdout_bytes.data, 1, result.stdout_bytes.length, stderr);
        if (result.stderr_bytes.length) fwrite(result.stderr_bytes.data, 1, result.stderr_bytes.length, stderr);
        fprintf(stderr, "tool status %u, exit %d, OS error %u, operation %s\n", (unsigned)status,
            result.exit_code, (unsigned)diagnostic.os_error, diagnostic.operation ? diagnostic.operation : "exit");
        exit(1);
    }
    CHECK(!result.stdout_bytes.truncated && !result.stderr_bytes.truncated);
    xtc_process_result_free(&result);
    xtc_process_free(process);
}

static void compile_and_link(XrCompileResources *resources, const XtcHostToolchainView *host) {
    static const uint8_t source[] = "#include <stdint.h>\n#include <stdlib.h>\n"
        "int64_t xrp_call_scalar(int64_t n) { return n + 7; }\n";
    XrOsIoPolicy policy = xr_compile_io_policy(resources);
    XtcXirWorkspaceRequest request = {host->workspace_parent, {XR_PATH_LIMIT_MAX_PATH, 8, 65536}};
    XtcXirWorkspace *workspace = NULL;
    CHECK(xtc_xir_workspace_new(resources, &request, &workspace) == XTC_XIR_WORKSPACE_OK);
    CHECK(xtc_xir_workspace_create_restricted(workspace) == XTC_XIR_WORKSPACE_OK);
    const char *cwd = xtc_xir_workspace_paths(workspace)->output;
    char *source_path = NULL, *object_path = NULL, *image_path = NULL;
    CHECK(xr_path_join_owned(&policy, cwd, "package.c", &source_path) == XR_OS_IO_OK);
    CHECK(xr_path_join_owned(&policy, cwd, "package.obj", &object_path) == XR_OS_IO_OK);
    CHECK(xr_path_join_owned(&policy, cwd, "package.dll", &image_path) == XR_OS_IO_OK);
    CHECK(xr_os_io_write_new_file_sync(&policy, source_path, source, sizeof(source) - 1) == XR_OS_IO_OK);
    const char *const compile[] = {host->compiler, "/TC", "/std:c11", "/utf-8", "/W4", "/WX", "/O2", "/X",
        "/Zl", "/c", "/I", host->msvc.vc_include, "/I", host->msvc.ucrt_include, "/Fopackage.obj", source_path, NULL};
    run_tool(resources, host, cwd, compile);
    XtcXirFileLease *object = NULL;
    CHECK(xtc_xir_file_lease_open(resources, object_path, &object) == XR_XIR_TARGET_OK);
    const XtcXirFileFacts *facts = xtc_xir_file_lease_facts(object);
    void *object_bytes = NULL;
    size_t object_size = 0;
    CHECK(facts && xtc_xir_file_lease_read(object, 1024 * 1024, &object_bytes, &object_size) == XR_XIR_TARGET_OK);
    CHECK(object_size >= 20 && !memcmp(object_bytes, "\x64\x86", 2));
    xr_compile_resources_free(object_bytes);
    wchar_t *wide_object = NULL;
    CHECK(xr_win_utf8_path_owned(&policy, facts->path, &wide_object) == XR_OS_IO_OK);
    HANDLE write = CreateFileW(wide_object, GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(write == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION);
    CHECK(!DeleteFileW(wide_object) && GetLastError() == ERROR_SHARING_VIOLATION);
    const char *const link[] = {host->linker, "/DLL", "/MACHINE:X64", "/NODEFAULTLIB", "/MANIFEST:NO",
        "/INCREMENTAL:NO", "/NOENTRY", "/FIXED:NO", "/DYNAMICBASE", "/Brepro", "/WX",
        "/EXPORT:xrp_call_scalar", "/OUT:package.dll", facts->path, NULL};
    run_tool(resources, host, cwd, link);
    XtcXirFileLease *image = NULL;
    CHECK(xtc_xir_file_lease_open(resources, image_path, &image) == XR_XIR_TARGET_OK);
    void *bytes = NULL;
    size_t size = 0;
    CHECK(xtc_xir_file_lease_read(image, 1024 * 1024, &bytes, &size) == XR_XIR_TARGET_OK);
    CHECK(size >= 512 && !memcmp(bytes, "MZ", 2));
    xr_compile_resources_free(bytes);
    xtc_xir_file_lease_free(image);
    xtc_xir_file_lease_free(object);
    xr_compile_resources_free(wide_object);
    xr_compile_resources_free(source_path);
    xr_compile_resources_free(object_path);
    xr_compile_resources_free(image_path);
    CHECK(xtc_xir_workspace_close(&workspace, 1024) == XTC_XIR_WORKSPACE_OK);
}

int main(int argc, char **argv) {
    CHECK(argc == 2 || argc == 3);
    bool accepted = !strcmp(argv[1], "accept");
    CHECK(accepted || !strcmp(argv[1], "refuse"));
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, true};
    XrCompileResources *resources = NULL;
    CHECK(xr_compile_resources_new(&limits, &resources) == XR_COMPILE_RESOURCE_OK);
    XrCompileResourceStats initial = {0}, final = {0};
    CHECK(xr_compile_resources_stats(resources, &initial) == XR_COMPILE_RESOURCE_OK);
    XtcHostToolchain *owner = NULL;
    XtcHostDiagnostic diagnostic = {0};
    XtcHostToolchainRequest request = {.compiler = argc == 3 ? argv[2] : NULL, .timeout_ms = 30000,
        .output_limit = 1024 * 1024, .installed_msvc = true};
    XtcHostStatus status = xtc_host_toolchain_open(resources, &request, &owner, &diagnostic);
    if (accepted && status != XTC_HOST_OK)
        fprintf(stderr, "installed MSVC status %u, stage %u, code %d, OS error %u\n",
            (unsigned)status, (unsigned)diagnostic.stage, diagnostic.code, (unsigned)diagnostic.os_error);
    CHECK(accepted == (status == XTC_HOST_OK) && accepted == (owner != NULL));
    CHECK(!diagnostic.probe && !diagnostic.exit_observed);
    if (accepted) compile_and_link(resources, xtc_host_toolchain_view(owner));
    xtc_host_toolchain_free(owner);
    CHECK(xr_compile_resources_stats(resources, &final) == XR_COMPILE_RESOURCE_OK);
    CHECK(final.held_bytes == initial.held_bytes);
    xr_compile_resources_release(resources);
    return 0;
}
