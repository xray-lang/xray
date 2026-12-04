/* Exercise governed JSON sources with a physical root, embedded bytes and a cold catalog. */
#include "../../../lir/lir_catalog_execution.h"

static XrXirStatus publish(const XrXirCompileContext *context, XrXirSourceResult *source,
    XrXirLibraryModuleInput *bindings, size_t count, XrXirLibraryCatalog **catalog) {
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(source->checked, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_source_result_free(source);
    XrXirLibraryInput input = {.packet=packet.bytes, .length=packet.length, .modules=bindings, .module_count=count};
    xr_sha256(input.packet, input.length, input.sha256);
    XrXirStatus status = xr_xir_compile_library_catalog_new_v2(context, &input, 1, catalog);
    xr_xir_compile_checked_packet_free(&packet);
    return status;
}

static void check_invalid_catalog_name(const XrXirCompileContext *context, const char *root,
    const char *logical) {
    const char code[] = "export fn value()->i64 {return 7}\n";
    XrModuleIdentityAuthority owner = {XR_MODULE_IDENTITY_STDLIB, "json", NULL};
    XrXirSourceText input = {logical, code, sizeof(code)-1};
    XrXirSourceResult source = {0};
    CHECK(source_check(context, &owner, NULL, NULL, XR_XIR_LIBRARY, NULL, &input, &source) == XR_XIR_OK);
    owner.physical_root = root;
    XrXirLibraryModuleInput binding = {owner, logical};
    XrXirLibraryCatalog *catalog = NULL;
    CHECK(publish(context, &source, &binding, 1, &catalog) == XR_XIR_BAD_STRUCTURE && !catalog);
}

static XrXirLibraryCatalog *source_catalog(const XrXirCompileContext *context, const char *source_root,
    const char *provider_path, const char *bound_root, const char *const *paths, size_t count) {
    XrModuleIdentityAuthority owner = {XR_MODULE_IDENTITY_STDLIB, "json", source_root};
    XrModuleIdentityAuthority bound = {XR_MODULE_IDENTITY_STDLIB, "json", bound_root};
    XrXirSourceResult source = {0};
    CHECK(source_check(context, &owner, provider_path, source_root, XR_XIR_LIBRARY, NULL, NULL, &source) == XR_XIR_OK);
    XrXirLibraryModuleInput bindings[3] = {0};
    const XrXirModule *module = xr_xir_compile_artifact_module(source.checked);
    CHECK(count <= sizeof(bindings) / sizeof(*bindings));
    CHECK(module && module->declarations && module->declarations->module_count == count);
    for (size_t i = 0; i < count; ++i) {
        char *identity = NULL;
        CHECK(xr_compile_module_identity_from_logical(context->resources, &owner, paths[i], &identity) == XR_MODULE_OK);
        for (size_t n = 0; n < count; ++n) {
            const XrXirSourceModule *actual = &module->declarations->modules[n];
            if (actual->name_length == strlen(identity) && !memcmp(actual->name, identity, actual->name_length))
                bindings[n] = (XrXirLibraryModuleInput){bound, paths[i]};
        }
        xr_compile_resources_free(identity);
    }
    for (size_t n = 0; n < count; ++n) CHECK(bindings[n].logical_path);
    XrXirLibraryCatalog *catalog = NULL;
    CHECK(publish(context, &source, bindings, count, &catalog) == XR_XIR_OK);
    return catalog;
}

int main(int argc, char **argv) {
    CHECK(argc == 7);
    bool embedded = !strcmp(argv[1], "embedded");
    bool cold = !strcmp(argv[1], "catalog");
    bool inspection = !strcmp(argv[1], "inspection-catalog");
    CHECK(embedded || cold || inspection || !strcmp(argv[1], "disk"));
#if XR_OS_WINDOWS
    CHECK(_setmode(_fileno(stdout), _O_BINARY) >= 0);
    CHECK(_setmode(_fileno(stderr), _O_BINARY) >= 0);
#endif
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, false};
    XrXirCompileContext context = {.limits=xr_xir_compile_default_limits()};
    CHECK(xr_compile_resources_new(&limits, &context.resources) == XR_COMPILE_RESOURCE_OK);
    XrModuleIdentityAuthority owner = {XR_MODULE_IDENTITY_STDLIB, "json", embedded ? NULL : argv[4]};
    if (cold) {
        check_invalid_catalog_name(&context, argv[4], "json/-scan.xr");
        check_invalid_catalog_name(&context, argv[4], "json/scan-.xr");
        check_invalid_catalog_name(&context, argv[4], "json/scan--number.xr");
    }
    XrXirLibraryCatalog *catalog = NULL;
    if (cold) {
        static const char *paths[] = {"json/syntax.xr", "json/lexical-string.xr", "json/number-decoding.xr"};
        catalog = source_catalog(&context, argv[2], argv[3], argv[4], paths, sizeof(paths) / sizeof(*paths));
    } else if (inspection) {
        static const char *paths[] = {"json/inspection.xr"};
        catalog = source_catalog(&context, argv[2], argv[3], argv[4], paths, sizeof(paths) / sizeof(*paths));
    }
    size_t size = 0;
    char *code = xr_file_read_all(argv[5], "rb", &size);
    CHECK(code);
    const char *entry = embedded ? NULL : argv[5];
    XrXirSourceText text = {"json/entry.xr", code, size};
    XrXirSourceResult result = {0};
    XrXirStatus status = source_check(&context, &owner, entry, owner.physical_root, XR_XIR_PROGRAM,
        catalog, &text, &result);
    xr_free(code);
    xr_xir_compile_library_catalog_free(catalog);
    if (status == XR_XIR_OK) {
        execute_source(&result, context.resources, argv[5], argv[6], true, true);
    } else CHECK(!result.checked && !result.snapshot);
    xr_compile_resources_release(context.resources);
    return status == XR_XIR_OK ? 0 : 1;
}
