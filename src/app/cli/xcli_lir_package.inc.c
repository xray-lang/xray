/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xcli_lir_package.inc.c - Package-owned scalar C symbols
 */
static bool native_package_symbol(const XrLirFunctionView *view) {
    static const char *const keywords[] = {
        "auto", "break", "case", "char", "const", "continue", "default", "do", "double", "else", "enum",
        "extern", "float", "for", "goto", "if", "inline", "int", "long", "register", "restrict", "return",
        "short", "signed", "sizeof", "static", "struct", "switch", "typedef", "union", "unsigned", "void",
        "volatile", "while", "main"
    };
    if (!view->name_length || view->name_length > 63 ||
        (view->name_length >= 9 && !memcmp(view->name, "xrp_call_", 9))) return false;
    for (size_t i = 0; i < sizeof(keywords) / sizeof(*keywords); ++i)
        if (view->name_length == strlen(keywords[i]) && !memcmp(view->name, keywords[i], view->name_length))
            return false;
    for (size_t i = 0; i < view->name_length; ++i) {
        char byte = view->name[i];
        if ((byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z')) continue;
        if (!i || ((byte < '0' || byte > '9') && byte != '_')) return false;
    }
    return true;
}

static bool native_package_hash(const uint8_t *bytes, size_t size, const char *expected) {
    static const char hex[] = "0123456789abcdef";
    uint8_t digest[32];
    xr_sha256(bytes, size, digest);
    for (size_t i = 0; i < sizeof(digest); ++i)
        if (expected[i * 2] != hex[digest[i] >> 4] || expected[i * 2 + 1] != hex[digest[i] & 15])
            return false;
    return true;
}

static const XrNativeUnit *native_package_c_unit(const XrNativePackagePlan *package,
    const XrOsIoPolicy *policy, bool vm) {
    const XrNativeUnit *unit = xr_native_package_scalar_source(package, NULL);
    if (!unit || !xr_native_package_plan_uses_policy(package, policy) ||
        (!vm && package->target_count)) return NULL;
    for (uint32_t i = 0; i < package->target_count; ++i) {
        const XrNativeTargetPlan *target = &package->targets[i];
        if (strcmp(target->triple, XTC_BUILD_HOST_TARGET)) continue;
        if (strcmp(target->profile, "release") || target->system_link_count ||
            (target->visibility && strcmp(target->visibility, "default"))) return NULL;
    }
    if (unit->kind != XR_NATIVE_UNIT_C || unit->source_count != 1 || unit->include_dir_count ||
        unit->define_count || unit->system_link_count || strcmp(unit->language_standard, "c11") ||
        strcmp(unit->optimization, "release") || strcmp(unit->visibility, "default") ||
        strcmp(unit->warning_policy, "strict") || (unit->cpu_feature && strcmp(unit->cpu_feature, "baseline")))
        return NULL;
    return unit;
}

static bool native_package_stage(XrCompileResources *resources, const XrCliNativeOptions *options,
    uint32_t count, const char *destination, bool vm) {
    XrOsIoPolicy policy = xr_compile_io_policy(resources);
    const XrNativeUnit *unit = native_package_c_unit(options->package, &policy, vm);
    if (!unit) {
        fputs("package C linkage requires one audited C11 release source with default visibility and strict warnings\n", stderr);
        return false;
    }
    uint8_t *source = NULL;
    size_t size = 0;
    char *combined = NULL;
    bool okay = false;
    if (xr_os_io_read_regular_file(&policy, unit->sources[0], 16u * 1024u * 1024u, &source, &size) != XR_OS_IO_OK ||
        !native_package_hash(source, size, unit->source_hashes[0])) {
        fputs("package C source could not be read at its authorized SHA-256\n", stderr);
        goto cleanup;
    }
    static const char header[] = "#include <stdint.h>\n";
    size_t available = SIZE_MAX - size - sizeof(header);
    size_t per_bridge = vm ? 320u : 256u;
    if (count > available / per_bridge) goto cleanup;
    size_t capacity = size + sizeof(header) + (size_t)count * per_bridge;
    if (xr_compile_resources_alloc(resources, capacity, (void **)&combined) != XR_COMPILE_RESOURCE_OK)
        goto cleanup;
    memcpy(combined, header, sizeof(header));
    size_t used = sizeof(header) - 1;
    for (uint32_t f = 0; f < xr_lir_function_count(options->module); ++f) {
        XrLirFunction id;
        XrLirFunctionView view;
        if (!xr_cli_lir_package_function(options->module, f, &id, &view)) continue;
        if (!native_package_symbol(&view)) {
            fputs("package C symbol requires a portable C identifier\n", stderr);
            goto cleanup;
        }
        if (vm && !xr_native_package_scalar_contract(options->package, unit, view.name, view.name_length)) {
            fputs("package C linkage requires its shipping scalar contract\n", stderr);
            goto cleanup;
        }
        const int name = (int)view.name_length;
        /* Internal linkage proves this unit defines the symbol. Defining the bridge
         * first also keeps macros in the native source out of its direct call. */
        int added = vm
            ? snprintf(combined + used, capacity - used, "static int64_t %.*s(int64_t);\n"
                "int64_t xrp_call_%.*s(int64_t value) { return %.*s(value); }\n",
                name, view.name, name, view.name, name, view.name)
            : snprintf(combined + used, capacity - used, "static int64_t %.*s(int64_t);\n"
                "int64_t xrp_call_%" PRIu32 "(int64_t value) { return %.*s(value); }\n",
                name, view.name, id.id, name, view.name);
        if (added < 0 || (size_t)added >= capacity - used) goto cleanup;
        used += (size_t)added;
    }
    if (size) memcpy(combined + used, source, size);
    okay = xr_os_io_write_new_file_sync(&policy, destination, (const uint8_t *)combined, used + size) == XR_OS_IO_OK;
cleanup:
    xr_compile_resources_free(combined);
    xr_compile_resources_free(source);
    return okay;
}

#if XR_CLI_NATIVE_VM_MACHO
#include "xcli_macho_package.inc.c"

/* A foreign account must not be able to replace any compiler I/O ancestor.
 * The compiler receives its private child of the system sticky directory,
 * independently of the invoking process's temporary-directory environment. */
static bool native_package_private_parent(void) {
    struct stat root, shared;
    return !lstat("/private", &root) && S_ISDIR(root.st_mode) && !root.st_uid && !(root.st_mode & 022) &&
        !lstat("/private/tmp", &shared) && S_ISDIR(shared.st_mode) && !shared.st_uid &&
        (shared.st_mode & S_ISVTX);
}

static bool native_package_builtin_headers(XrCompileResources *resources, const XtcHostToolchainView *host,
    const char *cwd, char **headers) {
    NativeCommand command;
    native_command_init(&command, resources, host, cwd);
    XrProcessByteBuffer printed = {0};
    bool okay = native_command_run_capture(&command, "VM compiler resource directory",
        native_arg(&command, "-print-resource-dir"), &printed);
    size_t length = printed.length;
    while (length && (printed.data[length - 1] == '\r' || printed.data[length - 1] == '\n')) --length;
    char *directory = NULL, *include = NULL;
    XrOsIoPolicy policy = xr_compile_io_policy(resources);
    okay = okay && length && printed.data[0] == '/' && !memchr(printed.data, 0, length) &&
        !memchr(printed.data, '\n', length) &&
        xr_compile_resources_alloc(resources, length + 1, (void **)&directory) == XR_COMPILE_RESOURCE_OK;
    if (okay) {
        memcpy(directory, printed.data, length);
        directory[length] = 0;
        okay = xr_path_join_owned(&policy, directory, "include", &include) == XR_OS_IO_OK &&
            xr_realpath_owned(&policy, include, headers) == XR_OS_IO_OK;
    }
    xr_compile_resources_free(printed.data);
    xr_compile_resources_free(directory);
    xr_compile_resources_free(include);
    return okay;
}

static bool native_package_include_child(const char *path, const char *directory) {
    size_t length = strlen(directory);
    return !strncmp(path, directory, length) && path[length] == '/';
}

typedef struct NativePackageImagePaths {
    const char *source, *object, *image, *dependencies, *headers, *sdk;
} NativePackageImagePaths;

/* System includes are suppressed when producing this image. Only compiler
 * builtin headers and the selected SDK's driver settings can supplement
 * the package's exact staged C file. */
static bool native_package_image_dependencies(XrCompileResources *resources,
    const NativePackageImagePaths *paths, const NativeCommand *command) {
    XrOsIoPolicy policy = xr_compile_io_policy(resources);
    XrDependencyFacts *facts = NULL;
    uint8_t *data = NULL;
    size_t size = 0;
    char *sdk_settings = NULL, *sdk_real = NULL;
    const size_t limit = 128u * 1024u;
    bool okay = xr_os_io_read_regular_file(&policy, paths->dependencies, limit, &data, &size) == XR_OS_IO_OK;
    XrDependencyInput input = {XR_DEPENDENCY_POSIX_MAKE, data, size, command->spec.argv,
        (uint32_t)command->count};
    XrDependencyLimits limits = {limit, XR_PATH_LIMIT_MAX_PATH, 256};
    okay = okay && xtc_dependencies_parse(resources, &input, limits, &facts) == XR_XIR_TARGET_OK &&
        xtc_dependencies_target(facts) && !strcmp(xtc_dependencies_target(facts), paths->object);
    if (okay && xr_path_join_owned(&policy, paths->sdk, "SDKSettings.json", &sdk_settings) == XR_OS_IO_OK)
        (void)xr_realpath_owned(&policy, sdk_settings, &sdk_real);
    bool source = false;
    for (uint32_t i = 0; okay && i < xtc_dependencies_count(facts); ++i) {
        const XrDependencyRecord *record = xtc_dependencies_record(facts, i);
        if (!strcmp(record->path, paths->source)) {
            source = true;
            continue;
        }
        char *canonical = NULL;
        okay = xr_realpath_owned(&policy, record->path, &canonical) == XR_OS_IO_OK &&
            (native_package_include_child(canonical, paths->headers) ||
             (sdk_real && !strcmp(canonical, sdk_real)));
        xr_compile_resources_free(canonical);
    }
    xtc_dependencies_free(facts);
    xr_compile_resources_free(data);
    xr_compile_resources_free(sdk_settings);
    xr_compile_resources_free(sdk_real);
    return okay && source;
}

static bool native_package_platform(NativeCommand *command, const XtcHostToolchainView *host) {
    return native_arg(command, "-isysroot") && native_arg(command, host->posix.sysroot) &&
        native_arg(command, "-arch") && native_arg(command, host->posix.arch);
}

static bool native_package_compile_object(NativeCommand *command, const XtcHostToolchainView *host,
    const NativePackageImagePaths *paths) {
    static const char *const switches[] = {
        "-std=c11", "-Wall", "-Wextra", "-Werror", "-pedantic", "-O3", "-ffp-contract=off",
        "-fPIC", "-fno-stack-protector", "-fno-unwind-tables", "-fno-asynchronous-unwind-tables",
        "-fno-gnu-inline-asm", "-nostdinc", "-ibuiltininc",
    };
    bool okay = true;
    for (size_t i = 0; okay && i < sizeof(switches) / sizeof(switches[0]); ++i)
        okay = native_arg(command, switches[i]);
    return native_command_run(command, "package object compile", okay && native_package_platform(command, host) &&
        native_arg(command, "-MD") && native_arg(command, "-MF") &&
        native_arg(command, paths->dependencies) && native_arg(command, "-c") &&
        native_arg(command, paths->source) && native_arg(command, "-o") && native_arg(command, paths->object));
}

static bool native_package_link_image(NativeCommand *command, const XtcHostToolchainView *host,
    const NativePackageImagePaths *paths) {
    /* Apple ld requires libSystem in a bundle. Admission forbids any use
     * of its symbols and copies only the accepted text, without dyld. */
    return native_command_run(command, "package image link", native_package_platform(command, host) &&
        native_arg(command, "-nostdlib") && native_arg(command, "-bundle") &&
        native_arg(command, "-Wl,-no_compact_unwind") && native_arg(command, "-Wl,-no_fixup_chains") &&
        native_arg(command, "-Wl,-no_uuid") && native_arg(command, paths->object) &&
        native_arg(command, "-lSystem") && native_arg(command, "-o") && native_arg(command, paths->image));
}

typedef struct NativePackageArtifacts {
    uint8_t *image, *object;
    size_t image_size, object_size;
    XrCliVmImageText text;
} NativePackageArtifacts;

/* The selected Apple host toolchain is trusted. Build the typed object once
 * and prove it produces the declared image. Native linking uses that same
 * object so it cannot change the C language or preprocessing context. */
static bool native_package_artifacts(XrCompileResources *resources, const XrCliNativeOptions *options,
    bool keep_object, NativePackageArtifacts *artifacts) {
    const XrNativeUnit *authorized = NULL;
    if (!xr_native_package_scalar_source(options->package, &authorized) || !authorized ||
        authorized->include_dir_count || authorized->define_count || authorized->system_link_count) {
        fputs("package C call has no verified VM binding: declare its hashed dynamic image\n", stderr);
        return false;
    }
    uint32_t count = xr_cli_lir_package_function_count(options->module);
    if (count != 1) {
        fputs("native package image requires exactly one shipping scalar declaration\n", stderr);
        return false;
    }
    if (!native_package_private_parent()) {
        fputs("native package VM image needs the protected system temporary directory\n", stderr);
        return false;
    }
    XtcHostToolchain *toolchain = NULL;
    XtcXirWorkspace *workspace = NULL;
    char *source = NULL, *object = NULL, *image = NULL, *dependencies = NULL, *headers = NULL;
    NativePackageArtifacts verified = {0};
    uint8_t *linked = NULL;
    size_t linked_size = 0;
    XrOsIoPolicy policy = xr_compile_io_policy(resources);
    const size_t image_limit = 16u * 1024u * 1024u;
    XtcHostToolchainRequest request = {.compiler = "/usr/bin/clang", .workspace_parent = "/private/tmp",
        .timeout_ms = NATIVE_TOOL_TIMEOUT_MS, .output_limit = 1024 * 1024, .system_sdk = true};
    bool okay = false;
    if (xr_os_io_read_regular_file(&policy, authorized->sources[0], image_limit,
            &verified.image, &verified.image_size) != XR_OS_IO_OK ||
        !native_package_hash(verified.image, verified.image_size, authorized->source_hashes[0])) {
        fputs("package VM image could not be read at its authorized SHA-256\n", stderr);
        goto cleanup;
    }
    if (xtc_host_toolchain_open(resources, &request, &toolchain, NULL) != XTC_HOST_OK) {
        fputs("cannot locate the native package VM image compiler\n", stderr);
        goto cleanup;
    }
    const XtcHostToolchainView *host = xtc_host_toolchain_view(toolchain);
    XtcXirWorkspaceRequest temporary = {host->workspace_parent, {XR_PATH_LIMIT_MAX_PATH, 8, 65536}};
    if (xtc_xir_workspace_new(resources, &temporary, &workspace) != XTC_XIR_WORKSPACE_OK ||
        xtc_xir_workspace_create(workspace) != XTC_XIR_WORKSPACE_OK) goto cleanup;
    const XtcXirWorkspacePaths *paths = xtc_xir_workspace_paths(workspace);
    if (xr_path_join_owned(&policy, paths->input, "package.c", &source) != XR_OS_IO_OK ||
        xr_path_join_owned(&policy, paths->output, "package.o", &object) != XR_OS_IO_OK ||
        xr_path_join_owned(&policy, paths->output, "package.bundle", &image) != XR_OS_IO_OK ||
        xr_path_join_owned(&policy, paths->output, "package.d", &dependencies) != XR_OS_IO_OK ||
        !native_package_builtin_headers(resources, host, paths->input, &headers) ||
        !native_package_stage(resources, options, count, source, true))
        goto cleanup;
    NativePackageImagePaths inputs = {source, object, image, dependencies, headers, host->posix.sysroot};
    NativeCommand command;
    native_command_init(&command, resources, host, paths->input);
    if (!native_package_compile_object(&command, host, &inputs)) goto cleanup;
    if (!native_package_image_dependencies(resources, &inputs, &command)) {
        fputs("package VM compiler used undeclared inputs\n", stderr);
        goto cleanup;
    }
    native_command_init(&command, resources, host, paths->input);
    if (!native_package_link_image(&command, host, &inputs)) goto cleanup;
    if (xr_os_io_read_regular_file(&policy, image, image_limit, &linked, &linked_size) != XR_OS_IO_OK ||
        linked_size != verified.image_size || memcmp(linked, verified.image, linked_size)) {
        fputs("package VM image differs from the verified typed C build\n", stderr);
        goto cleanup;
    }
    if (!native_package_image_text(verified.image, verified.image_size,
            options->package->symbols[0].xray_name, &verified.text)) {
        fputs("package VM image requires immutable scalar text without imports, initializers or fixups\n", stderr);
        goto cleanup;
    }
    if (keep_object && xr_os_io_read_regular_file(&policy, object, image_limit,
            &verified.object, &verified.object_size) != XR_OS_IO_OK) goto cleanup;
    okay = true;
cleanup:
    if (!xr_cli_lir_workspace_close(&workspace, "native package VM image workspace")) okay = false;
    xr_compile_resources_free(source);
    xr_compile_resources_free(object);
    xr_compile_resources_free(image);
    xr_compile_resources_free(dependencies);
    xr_compile_resources_free(headers);
    xr_compile_resources_free(linked);
    xtc_host_toolchain_free(toolchain);
    if (okay) *artifacts = verified;
    else {
        xr_compile_resources_free(verified.image);
        xr_compile_resources_free(verified.object);
    }
    return okay;
}

XR_FUNC bool xr_cli_lir_vm_image(XrCompileResources *resources, const XrCliNativeOptions *options,
    uint8_t **bytes, XrCliVmImageText *text) {
    if (!resources || !options || !options->module || !bytes || *bytes || !text)
        return false;
    NativePackageArtifacts artifacts = {0};
    if (!native_package_artifacts(resources, options, false, &artifacts)) return false;
    *bytes = artifacts.image;
    *text = artifacts.text;
    return true;
}

/* The object and its image export stable names. The native program's existing
 * generated C refers to declaration IDs, which are local to that program. */
static bool native_package_aliases(XrCompileResources *resources, const XrLirModule *module,
    uint32_t count, const char *destination) {
    const size_t per_alias = 128;
    if (count > SIZE_MAX / per_alias) return false;
    size_t capacity = (size_t)count * per_alias, used = 0;
    char *aliases = NULL;
    if (xr_compile_resources_alloc(resources, capacity, (void **)&aliases) != XR_COMPILE_RESOURCE_OK)
        return false;
    bool okay = true;
    for (uint32_t f = 0; okay && f < xr_lir_function_count(module); ++f) {
        XrLirFunction id;
        XrLirFunctionView view;
        if (!xr_cli_lir_package_function(module, f, &id, &view)) continue;
        int added = snprintf(aliases + used, capacity - used, "_xrp_call_%.*s _xrp_call_%" PRIu32 "\n",
            (int)view.name_length, view.name, id.id);
        okay = added >= 0 && (size_t)added < capacity - used;
        if (okay) used += (size_t)added;
    }
    XrOsIoPolicy policy = xr_compile_io_policy(resources);
    okay = okay && xr_os_io_write_new_file_sync(&policy, destination, (const uint8_t *)aliases, used) == XR_OS_IO_OK;
    xr_compile_resources_free(aliases);
    return okay;
}
#endif
