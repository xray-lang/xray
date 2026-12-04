/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 * xtc_host_toolchain_installed_msvc.inc.c - System installed x64 MSVC selection
 */

static bool installed_msvc_folder(XtcHostToolchain *owner, const KNOWNFOLDERID *id, char **output) {
    PWSTR path = NULL;
    HRESULT status = SHGetKnownFolderPath(id, KF_FLAG_DEFAULT_PATH, NULL, &path);
    bool okay = SUCCEEDED(status) && path && path[0];
    if (okay) okay = local_io(owner, xr_win_utf16_text_owned(&owner->policy, path, output));
    else local_fail(owner, XTC_HOST_UNRESOLVED, XTC_HOST_FILESYSTEM, (int)status);
    CoTaskMemFree(path);
    return okay;
}

static bool installed_msvc_edition(XtcHostToolchain *owner, const char *hint,
    const char *const roots[2], char **output) {
    static const char *const editions[] = {
        "Microsoft Visual Studio/2022/Community", "Microsoft Visual Studio/2022/Professional",
        "Microsoft Visual Studio/2022/Enterprise", "Microsoft Visual Studio/2022/BuildTools",
    };
    for (size_t r = 0; r < 2; ++r) for (size_t e = 0; e < sizeof(editions) / sizeof(editions[0]); ++e) {
        char *candidate = NULL;
        bool same = false;
        bool okay = local_io(owner, xr_path_join_owned(&owner->policy, roots[r], editions[e], &candidate)) &&
            local_equal_path(owner, hint, candidate, &same);
        if (okay && same) {
            *output = candidate;
            return true;
        }
        xr_compile_resources_free(candidate);
        if (!okay) return false;
    }
    return local_fail(owner, XTC_HOST_UNSUPPORTED, XTC_HOST_SELF, 0);
}

/* Activation variables select installed versions. No activation command or
 * environment-provided executable path participates in this admission. */
static bool installed_msvc_discover(XtcHostToolchain *owner, const XtcHostToolchainRequest *request) {
    enum {HOST, TARGET, INSTALL, VC_PATH, VC_VERSION, SDK_PATH, SDK_VERSION, COUNT};
    static const char *const names[COUNT] = {
        "VSCMD_ARG_HOST_ARCH", "VSCMD_ARG_TGT_ARCH", "VSINSTALLDIR", "VCToolsInstallDir",
        "VCToolsVersion", "WindowsSdkDir", "WindowsSDKVersion",
    };
    char *hints[COUNT] = {0};
    char *programs = NULL, *programs_x86 = NULL, *edition = NULL, *vc_tools = NULL;
    char *version = NULL, *vc = NULL, *sdk = NULL, *system = NULL;
    owner->diagnostic.stage = XTC_HOST_ENVIRONMENT;
    bool okay = true;
    for (size_t i = 0; okay && i < COUNT; ++i)
        okay = local_io(owner, xr_os_io_environment_get(&owner->policy, names[i], &hints[i]));
    if (okay && (!local_environment_key(hints[HOST], "x64") || !local_environment_key(hints[TARGET], "x64")))
        okay = local_fail(owner, XTC_HOST_UNSUPPORTED, XTC_HOST_SELF, 0);
    if (okay) {
        owner->diagnostic.stage = XTC_HOST_PATHS;
        okay = installed_msvc_folder(owner, &FOLDERID_ProgramFilesX64, &programs) &&
            installed_msvc_folder(owner, &FOLDERID_ProgramFilesX86, &programs_x86);
    }
    const char *const roots[2] = {programs, programs_x86};
    if (okay) okay = installed_msvc_edition(owner, hints[INSTALL], roots, &edition) &&
        local_version_component(owner, hints[VC_VERSION], &version) &&
        local_io(owner, xr_path_join_owned(&owner->policy, edition, "VC/Tools/MSVC", &vc_tools)) &&
        local_io(owner, xr_path_join_owned(&owner->policy, vc_tools, version, &vc)) &&
        local_same_path(owner, hints[VC_PATH], vc) &&
        local_io(owner, xr_path_join_owned(&owner->policy, programs_x86, "Windows Kits/10", &sdk)) &&
        local_same_path(owner, hints[SDK_PATH], sdk);
    if (okay) {
        wchar_t windows[MAX_PATH];
        UINT count = GetSystemWindowsDirectoryW(windows, MAX_PATH);
        if (!count || count >= MAX_PATH)
            okay = local_fail(owner, XTC_HOST_UNRESOLVED, XTC_HOST_FILESYSTEM, 0);
        else okay = local_io(owner, xr_win_utf16_text_owned(&owner->policy, windows, &system));
    }
    const char *const values[4] = {vc, sdk, hints[SDK_VERSION], system};
    if (okay) okay = local_paths(owner, values, NULL) &&
        (!request->compiler || local_same_path(owner, request->compiler, owner->view.compiler));
    for (size_t i = 0; i < COUNT; ++i) xr_compile_resources_free(hints[i]);
    xr_compile_resources_free(programs);
    xr_compile_resources_free(programs_x86);
    xr_compile_resources_free(edition);
    xr_compile_resources_free(vc_tools);
    xr_compile_resources_free(version);
    xr_compile_resources_free(vc);
    xr_compile_resources_free(sdk);
    xr_compile_resources_free(system);
    return okay;
}
