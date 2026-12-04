/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xcli_lir_package.inc.c - Package-owned scalar C symbols
 */
static bool native_package_function(const XrLirModule *module, uint32_t ordinal,
    XrLirFunction *id, XrLirFunctionView *view) {
    return xr_lir_function_at(module, ordinal, id) == XR_LIR_OK &&
        xr_lir_function_view(module, *id, view) == XR_LIR_OK &&
        view->kind == XR_LIR_FUNCTION_EXTERNAL && view->extern_kind == XR_LIR_EXTERN_PACKAGE_C_I64;
}

static uint32_t native_package_function_count(const XrLirModule *module) {
    uint32_t count = 0;
    for (uint32_t f = 0; f < xr_lir_function_count(module); ++f) {
        XrLirFunction id;
        XrLirFunctionView view;
        count += native_package_function(module, f, &id, &view);
    }
    return count;
}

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
    const XrOsIoPolicy *policy) {
    if (!package || !xr_native_package_plan_uses_policy(package, policy) || !package->valid ||
        package->unit_count != 1 || package->symbol_count || package->target_count) return NULL;
    const XrNativeUnit *unit = &package->units[0];
    if (unit->kind != XR_NATIVE_UNIT_C || unit->source_count != 1 || unit->include_dir_count ||
        unit->define_count || unit->system_link_count || strcmp(unit->language_standard, "c11") ||
        strcmp(unit->optimization, "release") || strcmp(unit->visibility, "default") ||
        strcmp(unit->warning_policy, "strict") || (unit->cpu_feature && strcmp(unit->cpu_feature, "baseline")))
        return NULL;
    return unit;
}

static bool native_package_stage(XrCompileResources *resources, const XrCliNativeOptions *options,
    uint32_t count, const char *destination) {
    XrOsIoPolicy policy = xr_compile_io_policy(resources);
    const XrNativeUnit *unit = native_package_c_unit(options->package, &policy);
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
    if (count > available / 256u) goto cleanup;
    size_t capacity = size + sizeof(header) + (size_t)count * 256u;
    if (xr_compile_resources_alloc(resources, capacity, (void **)&combined) != XR_COMPILE_RESOURCE_OK)
        goto cleanup;
    memcpy(combined, header, sizeof(header));
    size_t used = sizeof(header) - 1;
    for (uint32_t f = 0; f < xr_lir_function_count(options->module); ++f) {
        XrLirFunction id;
        XrLirFunctionView view;
        if (!native_package_function(options->module, f, &id, &view)) continue;
        if (!native_package_symbol(&view)) {
            fputs("package C symbol requires a portable C identifier\n", stderr);
            goto cleanup;
        }
        const int name = (int)view.name_length;
        /* Internal linkage proves this unit defines the symbol. Defining the bridge
         * first also keeps macros in the native source out of its direct call. */
        int added = snprintf(combined + used, capacity - used,
            "static int64_t %.*s(int64_t);\n"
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
