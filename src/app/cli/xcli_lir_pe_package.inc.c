/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 * xcli_lir_pe_package.inc.c - Verify and lease installed-MSVC package objects
 */

typedef struct NativePackagePeArtifacts {
    XtcXirFileLease *object;
    uint8_t *image;
    XrCliVmImageText text;
    char alias[128];
} NativePackagePeArtifacts;

static void native_package_msvc_command(NativeCommand *command, XrCompileResources *resources,
    const XtcHostToolchainView *host, const char *cwd) {
    native_command_init(command, resources, host, cwd);
    command->spec.env_values[1] = cwd;
    command->spec.env_values[2] = cwd;
}

static bool native_package_msvc_include(const char *path, const char *directory) {
    size_t length = strlen(directory);
    return !strncmp(path, directory, length) && path[length] == '/';
}

static bool native_package_msvc_dependencies(XrCompileResources *resources, const XtcHostToolchainView *host,
    const char *source, const char *report, const NativeCommand *command) {
    XtcXirFileLease *lease = NULL;
    void *bytes = NULL;
    size_t size = 0;
    const size_t limit = 128u * 1024u;
    if (xtc_xir_file_lease_open(resources, report, &lease) != XR_XIR_TARGET_OK) return false;
    bool okay = xtc_xir_file_lease_read(lease, limit, &bytes, &size) == XR_XIR_TARGET_OK;
    xtc_xir_file_lease_free(lease);
    const uint8_t *text = bytes;
    if (size >= 3 && !memcmp(text, "\xef\xbb\xbf", 3)) { text += 3; size -= 3; }
    XrDependencyInput input = {XR_DEPENDENCY_MSVC_SOURCE_1_2, text, size, command->spec.argv,
        (uint32_t)command->count};
    XrDependencyLimits limits = {limit, XR_PATH_LIMIT_MAX_PATH, 256};
    XrDependencyFacts *facts = NULL;
    okay = okay && xtc_dependencies_parse(resources, &input, limits, &facts) == XR_XIR_TARGET_OK;
    bool has_source = false;
    for (uint32_t i = 0; okay && i < xtc_dependencies_count(facts); ++i) {
        const XrDependencyRecord *record = xtc_dependencies_record(facts, i);
        XtcXirFileLease *dependency = NULL;
        okay = xtc_xir_file_lease_open(resources, record->path, &dependency) == XR_XIR_TARGET_OK;
        if (okay) {
            const char *path = xtc_xir_file_lease_facts(dependency)->path;
            if (record->kind == XR_DEPENDENCY_SOURCE) {
                okay = !has_source && !strcmp(path, source);
                has_source |= okay;
            } else okay = record->kind == XR_DEPENDENCY_HEADER &&
                (native_package_msvc_include(path, host->msvc.vc_include) ||
                 native_package_msvc_include(path, host->msvc.ucrt_include));
        }
        xtc_xir_file_lease_free(dependency);
    }
    xtc_dependencies_free(facts);
    xr_compile_resources_free(bytes);
    return okay && has_source;
}

/* These arguments borrow the protected source and the installed toolchain.
 * The dependency report consumes the same argument list after the run. */
static bool native_package_msvc_object(NativeCommand *command, const XtcHostToolchainView *host,
    const char *source, const char *report) {
    return native_command_run(command, "package object compile",
        native_arg(command, "/TC") && native_arg(command, "/std:c11") && native_arg(command, "/utf-8") &&
        native_arg(command, "/W4") && native_arg(command, "/WX") && native_arg(command, "/O2") &&
        native_arg(command, "/X") && native_arg(command, "/Zl") && native_arg(command, "/c") &&
        native_arg(command, "/I") && native_arg(command, host->msvc.vc_include) &&
        native_arg(command, "/I") && native_arg(command, host->msvc.ucrt_include) &&
        native_arg(command, "/sourceDependencies") && native_arg(command, report) &&
        native_arg(command, "/Fopackage.obj") && native_arg(command, source));
}

static bool native_package_msvc_image(NativeCommand *command, const XtcHostToolchainView *host,
    const char *object, const char *symbol) {
    command->spec.executable = host->linker;
    command->spec.argv[0] = host->linker;
    return native_command_run(command, "package image link",
        native_arg(command, "/DLL") && native_arg(command, "/MACHINE:X64") && native_arg(command, "/NODEFAULTLIB") &&
        native_arg(command, "/MANIFEST:NO") && native_arg(command, "/INCREMENTAL:NO") && native_arg(command, "/FIXED:NO") &&
        native_arg(command, "/DYNAMICBASE") && native_arg(command, "/Brepro") && native_arg(command, "/WX") &&
        native_join(command, "/EXPORT:", symbol) && native_arg(command, "/NOENTRY") &&
        native_arg(command, "/OUT:package.dll") && native_arg(command, object));
}

/* The same file lease supplies the pre-link COFF verifier and both linkers.
 * An AOT caller keeps it through the final link, then closes the workspace. */
static bool native_package_pe_artifacts(XrCompileResources *resources, const XrCliNativeOptions *options,
    const XtcHostToolchainView *host, const XtcXirWorkspacePaths *paths, NativePackagePeArtifacts *artifacts) {
    const XrNativeUnit *image = NULL;
    if (!xr_native_package_scalar_source(options->package, &image) || !image ||
        image->include_dir_count || image->define_count || image->system_link_count ||
        xr_cli_lir_package_function_count(options->module) != 1) {
        fputs("package C call has no verified VM binding: declare one audited scalar image\n", stderr);
        return false;
    }
    XrLirFunction id = {0};
    XrLirFunctionView declaration = {0};
    for (uint32_t i = 0; i < xr_lir_function_count(options->module); ++i)
        if (xr_cli_lir_package_function(options->module, i, &id, &declaration)) break;
    char symbol[73];
    if (!native_package_symbol(&declaration)) return false;
    int name_length = snprintf(symbol, sizeof(symbol), "xrp_call_%.*s", (int)declaration.name_length, declaration.name);
    if (name_length <= 0 || (size_t)name_length >= sizeof(symbol)) return false;
    int alias_length = snprintf(artifacts->alias, sizeof(artifacts->alias),
        "/ALTERNATENAME:xrp_call_%" PRIu32 "=%s", id.id, symbol);
    if (alias_length <= 0 || (size_t)alias_length >= sizeof(artifacts->alias)) return false;

    XrOsIoPolicy policy = xr_compile_io_policy(resources);
    char *source = NULL, *report = NULL, *object = NULL, *linked = NULL;
    XtcXirFileLease *source_lease = NULL, *object_lease = NULL, *image_lease = NULL;
    void *object_bytes = NULL, *linked_bytes = NULL;
    uint8_t *authorized = NULL;
    size_t object_size = 0, linked_size = 0, image_size = 0;
    XrCliPeTextRange code = {0}, entry = {0};
    const size_t limit = 16u * 1024u * 1024u;
    bool okay = false;
    if (xr_os_io_read_regular_file(&policy, image->sources[0], limit, &authorized, &image_size) != XR_OS_IO_OK ||
        !native_package_hash(authorized, image_size, image->source_hashes[0])) {
        fputs("package VM image could not be read at its authorized SHA-256\n", stderr);
        goto cleanup;
    }
    if (xr_path_join_owned(&policy, paths->input, "package.c", &source) != XR_OS_IO_OK ||
        xr_path_join_owned(&policy, paths->output, "package-deps.json", &report) != XR_OS_IO_OK ||
        xr_path_join_owned(&policy, paths->output, "package.obj", &object) != XR_OS_IO_OK ||
        xr_path_join_owned(&policy, paths->output, "package.dll", &linked) != XR_OS_IO_OK ||
        !native_package_stage(resources, options, 1, source, true) ||
        xtc_xir_file_lease_open(resources, source, &source_lease) != XR_XIR_TARGET_OK) goto cleanup;
    const char *source_path = xtc_xir_file_lease_facts(source_lease)->path;
    NativeCommand command;
    native_package_msvc_command(&command, resources, host, paths->output);
    if (!native_package_msvc_object(&command, host, source_path, report)) goto cleanup;
    if (!native_package_msvc_dependencies(resources, host, source_path, report, &command)) {
        fputs("package VM compiler used undeclared inputs\n", stderr);
        goto cleanup;
    }
    if (xtc_xir_file_lease_open(resources, object, &object_lease) != XR_XIR_TARGET_OK ||
        xtc_xir_file_lease_read(object_lease, limit, &object_bytes, &object_size) != XR_XIR_TARGET_OK ||
        !xr_cli_pe_scalar_coff(object_bytes, object_size, symbol, (size_t)name_length, &code)) {
        fputs("package VM object requires a scalar COFF export with no relocations or directives\n", stderr);
        goto cleanup;
    }
    native_package_msvc_command(&command, resources, host, paths->output);
    if (!native_package_msvc_image(&command, host, xtc_xir_file_lease_facts(object_lease)->path, symbol)) goto cleanup;
    if (xtc_xir_file_lease_open(resources, linked, &image_lease) != XR_XIR_TARGET_OK ||
        xtc_xir_file_lease_read(image_lease, limit, &linked_bytes, &linked_size) != XR_XIR_TARGET_OK ||
        linked_size != image_size || memcmp(linked_bytes, authorized, linked_size)) {
        fputs("package VM image differs from the verified typed C build\n", stderr);
        goto cleanup;
    }
    if (!xr_cli_pe_scalar_image(authorized, image_size, symbol, (size_t)name_length,
        (const uint8_t *)object_bytes + code.offset, code.length, &entry)) {
        fputs("package VM image requires immutable scalar text without imports, initializers or fixups\n", stderr);
        goto cleanup;
    }
    artifacts->image = authorized;
    artifacts->object = object_lease;
    artifacts->text = (XrCliVmImageText){.mapping_size = entry.length, .offset = entry.offset,
        .length = entry.length, .entry = 0};
    object_lease = NULL;
    authorized = NULL;
    okay = true;
cleanup:
    xtc_xir_file_lease_free(image_lease);
    xtc_xir_file_lease_free(object_lease);
    xtc_xir_file_lease_free(source_lease);
    xr_compile_resources_free(authorized);
    xr_compile_resources_free(object_bytes);
    xr_compile_resources_free(linked_bytes);
    xr_compile_resources_free(source);
    xr_compile_resources_free(report);
    xr_compile_resources_free(object);
    xr_compile_resources_free(linked);
    return okay;
}

XR_FUNC bool xr_cli_lir_vm_image(XrCompileResources *resources, const XrCliNativeOptions *options,
    uint8_t **bytes, XrCliVmImageText *text) {
    if (!resources || !options || !options->module || !bytes || *bytes || !text) return false;
    XtcHostToolchain *toolchain = NULL;
    XtcHostToolchainRequest request = {.installed_msvc = true, .timeout_ms = NATIVE_TOOL_TIMEOUT_MS, .output_limit = 1024 * 1024};
    if (xtc_host_toolchain_open(resources, &request, &toolchain, NULL) != XTC_HOST_OK) {
        fputs("cannot locate the installed native package VM compiler and SDK\n", stderr);
        return false;
    }
    const XtcHostToolchainView *host = xtc_host_toolchain_view(toolchain);
    XtcXirWorkspaceRequest temporary = {host->workspace_parent, {XR_PATH_LIMIT_MAX_PATH, 8, 65536}};
    XtcXirWorkspace *workspace = NULL;
    NativePackagePeArtifacts artifacts = {0};
    bool okay = xtc_xir_workspace_new(resources, &temporary, &workspace) == XTC_XIR_WORKSPACE_OK &&
        xtc_xir_workspace_create_restricted(workspace) == XTC_XIR_WORKSPACE_OK &&
        native_package_pe_artifacts(resources, options, host, xtc_xir_workspace_paths(workspace), &artifacts);
    xtc_xir_file_lease_free(artifacts.object);
    if (!xr_cli_lir_workspace_close(&workspace, "native package VM image workspace")) okay = false;
    xtc_host_toolchain_free(toolchain);
    if (!okay) {
        xr_compile_resources_free(artifacts.image);
        return false;
    }
    *bytes = artifacts.image;
    *text = artifacts.text;
    return true;
}
