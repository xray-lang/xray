/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_catalog_root_driver.c - Execute a Checked stdlib dependency selected by its root
 */
#include "lir_catalog_execution.h"

typedef struct CatalogPath {
    const char *namespace_id;
    const char *logical;
} CatalogPath;

static XrXirLibraryCatalog *provider_catalog(const XrXirCompileContext *context,
    const char *physical, const char *bound, const char *entry, const char *fixture,
    bool transitive, bool json_number) {
    XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_STDLIB, "time", physical};
    XrXirSourceResult source = {0};
    size_t length = 0;
    char *bytes = xr_file_read_all(fixture, "rb", &length);
    CHECK(bytes);
    XrXirSourceText text = {"time/catalog_count.xr", bytes, length};
    CHECK(source_check(context, &authority, entry, physical, XR_XIR_LIBRARY, NULL, &text, &source) == XR_XIR_OK);
    xr_free(bytes);
    const XrXirModule *module = xr_xir_compile_artifact_module(source.checked);
    static const CatalogPath time_paths[] = {
        {"time", "time/catalog_count.xr"},
        {"time", "time/catalog_leaf.xr"},
    };
    static const CatalogPath number_paths[] = {
        {"time", "time/catalog_count.xr"},
        {"json", "json/number-document.xr"},
        {"json", "json/number-decoding.xr"},
        {"json", "json/float-decoding.xr"},
        {"json", "json/syntax.xr"},
        {"json", "json/lexical-string.xr"},
        {"json", "json/types.xr"},
        {"prelude", "prelude/builtin_symbols.def"},
    };
    const CatalogPath *paths = json_number ? number_paths : time_paths;
    const size_t number_count = sizeof(number_paths) / sizeof(*number_paths);
    size_t count = json_number ? number_count : transitive ? 2 : 1;
    CHECK(module && module->declarations && module->declarations->module_count == count);
    XrXirLibraryModuleInput bindings[sizeof(number_paths) / sizeof(*number_paths)] = {0};
    for (size_t i = 0; i < count; ++i) {
        XrModuleIdentityAuthority origin = {XR_MODULE_IDENTITY_STDLIB, paths[i].namespace_id, physical};
        XrModuleIdentityAuthority binding = {XR_MODULE_IDENTITY_STDLIB, paths[i].namespace_id, bound};
        char *canonical = NULL;
        CHECK(xr_compile_module_identity_from_logical(context->resources, &origin, paths[i].logical,
            &canonical) == XR_MODULE_OK);
        for (size_t ordinal = 0; ordinal < count; ++ordinal) {
            const XrXirSourceModule *actual = &module->declarations->modules[ordinal];
            if (actual->name_length == strlen(canonical) &&
                !memcmp(actual->name, canonical, actual->name_length))
                bindings[ordinal] = (XrXirLibraryModuleInput){binding, paths[i].logical};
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
        size_t root_ordinal = !strcmp(resources[0].logical_path, time_paths[0].logical) ? 0 : 1;
        CHECK(resources[root_ordinal].dependency_count == 1 &&
            resources[root_ordinal].dependencies[0] == &resources[1 - root_ordinal]);
    }
    return catalog;
}

int main(int argc, char **argv) {
    bool transitive = argc == 11 && !strcmp(argv[10], "transitive");
    bool json_number = argc == 11 && !strcmp(argv[10], "json-number");
    CHECK(argc == 10 || transitive || json_number);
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
        provider_catalog(&context, physical, bound, argv[4], argv[9], transitive, json_number);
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
    execute_source(&source, context.resources, argv[6], argv[8], vm, native);
    xr_compile_resources_release(context.resources);
    return 0;
}
