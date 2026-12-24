/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_catalog_root_driver.c - Execute a Checked stdlib dependency selected by its root
 */
#include "lir_catalog_execution.h"
#include "vm/register/xrbc_code_owner.h"
#include "runtime/native/xnative_execution.h"
#include "shared/xr_value_format_core.h"

/* A package names each module that it carries by a canonical identity, which
 * spells the authority and the path that a catalog binds. */
enum { catalog_module_limit = 64, catalog_text_limit = 1 << 15 };
typedef struct CatalogBindings {
    XrXirLibraryModuleInput rows[catalog_module_limit];
    char text[catalog_text_limit];
    size_t used;
} CatalogBindings;

static const char *catalog_text(CatalogBindings *bindings, const char *bytes, size_t length) {
    CHECK(length < catalog_text_limit - bindings->used);
    char *copy = bindings->text + bindings->used;
    memcpy(copy, bytes, length);
    copy[length] = '\0';
    bindings->used += length + 1;
    return copy;
}

/* The value after KEY in an identity is its decimal length, a colon and the
 * bytes themselves. */
static const char *catalog_field(CatalogBindings *bindings, const char *identity, const char *key) {
    const char *at = strstr(identity, key);
    CHECK(at);
    char *end = NULL;
    unsigned long length = strtoul(at + strlen(key), &end, 10);
    CHECK(*end == ':' && strlen(end + 1) >= length);
    return catalog_text(bindings, end + 1, length);
}

static size_t bind_catalog_modules(const XrXirModule *module, const char *bound, CatalogBindings *bindings) {
    CHECK(module && module->declarations && module->declarations->module_count &&
        module->declarations->module_count <= catalog_module_limit);
    for (uint32_t i = 0; i < module->declarations->module_count; ++i) {
        const XrXirSourceModule *actual = &module->declarations->modules[i];
        const char *identity = catalog_text(bindings, actual->name, actual->name_length);
        if (!strncmp(identity, "memory-module-v1:", 17)) {
            bindings->rows[i] = (XrXirLibraryModuleInput){
                {XR_MODULE_IDENTITY_MEMORY, catalog_field(bindings, identity, "id="), NULL}, NULL};
            continue;
        }
        CHECK(!strncmp(identity, "stdlib-module-v1:", 17));
        bindings->rows[i] = (XrXirLibraryModuleInput){
            {XR_MODULE_IDENTITY_STDLIB, catalog_field(bindings, identity, "module="), bound},
            catalog_field(bindings, identity, "path=")};
    }
    return module->declarations->module_count;
}

static XrXirLibraryCatalog *provider_catalog(const XrXirCompileContext *context,
    const char *physical, const char *bound, const char *entry, const char *fixture,
    bool transitive, bool json_parse) {
    XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_STDLIB, "time", physical};
    XrXirSourceResult source = {0};
    size_t length = 0;
    char *bytes = xr_file_read_all(fixture, "rb", &length);
    CHECK(bytes);
    XrXirSourceText text = {"time/catalog_count.xr", bytes, length};
    CHECK(source_check(context, &authority, entry, physical, XR_XIR_LIBRARY, NULL, &text, &source) == XR_XIR_OK);
    xr_free(bytes);
    const XrXirModule *module = xr_xir_compile_artifact_module(source.checked);
    CatalogBindings bindings = {0};
    size_t count = bind_catalog_modules(module, bound, &bindings);
    CHECK(json_parse ? count > 2 : count == (transitive ? 2 : 1));
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(source.checked, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_source_result_free(&source);
    XrXirLibraryInput input = {.packet = packet.bytes, .length = packet.length,
        .modules = bindings.rows, .module_count = count};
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
        size_t root_ordinal = !strcmp(resources[0].logical_path, "time/catalog_count.xr") ? 0 : 1;
        CHECK(resources[root_ordinal].dependency_count == 1 &&
            resources[root_ordinal].dependencies[0] == &resources[1 - root_ordinal]);
    }
    return catalog;
}

static const char assertion_module[] = "time/cold_assertion.xr";
static void cold_check_declaration(const XrXirSourceSnapshot *snapshot) {
    const XrXirSourceView *view = xr_xir_compile_source_snapshot_view(snapshot);
    CHECK(view && view->complete);
    unsigned matched = 0;
    for (uint32_t i = 0; i < view->declaration_count; ++i) {
        const XrXirSourceDeclaration *declaration = &view->declarations[i];
        if (declaration->kind != XR_XIR_SOURCE_FUNCTION || !declaration->name ||
            strcmp(declaration->name, "check")) continue;
        const XrXirSourceRange *range = &declaration->range;
        CHECK(range->module < view->module_count && view->modules[range->module].identity &&
            !strcmp(view->modules[range->module].identity, "stdlib-module-v1:module=4:time:path=22:time/cold_assertion.xr"));
        CHECK(range->line == 12 && range->column == 11 && range->end_line == 12 && range->end_column == 16);
        ++matched;
    }
    CHECK(matched == 1);
}

static void cold_produce(const XrXirCompileContext *context, const char *root,
    const char *entry, const char *output, bool json) {
    XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_STDLIB, json ? "json" : "time", root};
    XrXirSourceResult source = {0};
    CHECK(source_check(context, &authority, entry, root, XR_XIR_LIBRARY, NULL, NULL, &source) == XR_XIR_OK);
    const XrXirModule *module = xr_xir_compile_artifact_module(source.checked);
    CHECK(module && module->declarations);
    /* Emit the independent opcode coordinates so a packet test can remove a
     * required panic point even when other instructions share its source span. */
    for (uint32_t f = 0; !json && f < module->function_count; ++f) {
        const XrXirFunction *function = &module->functions[f];
        for (uint32_t i = 0; i < function->instruction_count; ++i) {
            if (function->instructions[i].op == XR_XIR_PANIC_ERROR)
                printf("%u %u\n", f, i + 1);
        }
    }
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(source.checked, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_source_result_free(&source);
    FILE *file = fopen(output, "wb");
    CHECK(file && fwrite(packet.bytes, 1, packet.length, file) == packet.length);
    CHECK(fclose(file) == 0);
    xr_xir_compile_checked_packet_free(&packet);
}

typedef struct ColdSite {
    const char *path;
    unsigned line, column, end_column;
} ColdSite;

static void cold_check_site(const XrtSourceLocation *actual, const ColdSite *expected) {
    CHECK(actual && actual->path && actual->path_length == strlen(expected->path));
    for (size_t i = 0; i < actual->path_length; ++i) {
        char a = actual->path[i], b = expected->path[i];
#if XR_OS_WINDOWS
        if (a == '\\') a = '/';
        if (b == '\\') b = '/';
#endif
        CHECK(a == b);
    }
    CHECK(actual->line == expected->line && actual->end_line == expected->line);
    CHECK(actual->column == expected->column && actual->end_column == expected->end_column);
}

/* The trace reports the failing start. Check the complete span on that
 * operation, not on an unrelated word that shares its line. */
static bool cold_site(const XrRbcProgram *program, const void *observation) {
    const ColdSite *site = observation;
    if (!site->line) return false;
    const XrRbcModule *module = xr_rbc_program_view(program);
    size_t matches = 0;
    for (size_t i = 0; i < module->function_count; ++i) {
        const XrRbcFunction *body = &module->functions[i];
        const XrRbcValueCode *code = xr_rbc_module_value_code(module, (uint32_t)i);
        for (size_t pc = 0; pc < body->code_count; ++pc) {
            uint32_t word = body->code[pc];
            if (site->line == 15) {
                if (xr_rbc_word_op(word) != XR_RBC_DIV) continue;
            } else {
                if (xr_rbc_word_op(word) != XR_RBC_VALUE_ACCESS) continue;
                CHECK(code && code->accesses && (word >> 16) < code->access_count);
                if (code->accesses[word >> 16].operation != XR_RBC_VALUE_PANIC_ERROR) continue;
            }
            CHECK(body->source_ids && pc < body->source_id_count);
            const XrtSourceLocation *actual = xrt_locations_get(xr_rbc_program_locations(program), body->source_ids[pc]);
            if (!actual || actual->line != site->line || actual->column != site->column) continue;
            cold_check_site(actual, site);
            ++matches;
        }
    }
    CHECK(matches == 1);
    return true;
}

static int cold_command(const XrXirCompileContext *context, int argc, char **argv) {
    const bool produce_json = !strcmp(argv[1], "cold-produce-json");
    const bool produce = produce_json || !strcmp(argv[1], "cold-produce");
    const bool json = !strcmp(argv[1], "cold-json");
    const bool stringable = !strcmp(argv[1], "cold-stringable");
    const bool plain = json || stringable || !strcmp(argv[1], "cold-format") || !strcmp(argv[1], "cold-map");
    const bool execute = plain || !strcmp(argv[1], "cold-execute");
    const bool reject = !strcmp(argv[1], "cold-reject");
    const bool reject_digest = !strcmp(argv[1], "cold-reject-digest");
    CHECK((produce && argc == 5) || (execute && argc == (plain ? 9 : 10)) ||
        ((reject || reject_digest) && argc == 5));
    XrOsIoPolicy policy = xr_compile_io_policy(context->resources);
    char *physical = NULL;
    CHECK(xr_realpath_owned(&policy, argv[2], &physical) == XR_OS_IO_OK);
    if (produce) {
        cold_produce(context, physical, argv[3], argv[4], produce_json);
        xr_compile_resources_free(physical);
        return 0;
    }

    size_t size = 0, digest_size = 0;
    char *packet = xr_file_read_all(argv[3], "rb", &size);
    char *digest = xr_file_read_all(argv[4], "rb", &digest_size);
    CHECK(packet && digest && digest_size == 32);
    XrXirArtifact *checked = NULL;
    XrXirStatus status = xr_xir_compile_checked_read(context, packet, size, &checked, NULL);
    if (reject) CHECK(status == XR_XIR_BAD_STRUCTURE && !checked);
    else CHECK(status == XR_XIR_OK && checked);
    CatalogBindings bindings = {0};
    size_t module_count = 1;
    if (checked) module_count = bind_catalog_modules(xr_xir_compile_artifact_module(checked), physical, &bindings);
    else bindings.rows[0] = (XrXirLibraryModuleInput){{XR_MODULE_IDENTITY_STDLIB, "time", physical}, assertion_module};
    xr_xir_compile_artifact_free(checked);

    XrXirLibraryInput input = {.packet = packet, .length = size, .modules = bindings.rows, .module_count = module_count};
    memcpy(input.sha256, digest, sizeof(input.sha256));
    XrXirLibraryCatalog *catalog = NULL;
    XrCompileResourceStats before = {0};
    CHECK(xr_compile_resources_stats(context->resources, &before) == XR_COMPILE_RESOURCE_OK);
    status = xr_xir_compile_library_catalog_new_v2(context, &input, 1, &catalog);
    xr_free(digest);
    xr_free(packet);
    if (!execute) {
        CHECK(status == XR_XIR_BAD_STRUCTURE && !catalog);
        XrCompileResourceStats after = {0};
        CHECK(xr_compile_resources_stats(context->resources, &after) == XR_COMPILE_RESOURCE_OK);
        CHECK(after.held_bytes == before.held_bytes);
        xr_compile_resources_free(physical);
        return 0;
    }
    if (status != XR_XIR_OK) fprintf(stderr, "cold catalog: %u\n", (unsigned)status);
    CHECK(status == XR_XIR_OK && catalog);
    size_t count = 0;
    const XrModuleResourceBinding *rows = xr_xir_compile_library_catalog_resources_v2(catalog, &count);
    CHECK(count == module_count && rows);
    for (size_t i = 0; i < count; ++i) {
        CHECK(rows[i].checked && rows[i].authority.kind == bindings.rows[i].authority.kind);
        if (bindings.rows[i].authority.kind == XR_MODULE_IDENTITY_MEMORY) {
            CHECK(!rows[i].logical_path && !rows[i].authority.physical_root);
            CHECK(!strcmp(rows[i].authority.namespace_id, bindings.rows[i].authority.namespace_id));
        } else {
            CHECK(!strcmp(rows[i].logical_path, bindings.rows[i].logical_path));
            CHECK(!strcmp(rows[i].authority.physical_root, physical));
        }
    }
    char *consumer = NULL;
    CHECK(xr_realpath_owned(&policy, argv[5], &consumer) == XR_OS_IO_OK);
    XrModuleIdentityAuthority authority = json || stringable ?
        (XrModuleIdentityAuthority){XR_MODULE_IDENTITY_STDLIB, json ? "json" : "time", physical} :
        (XrModuleIdentityAuthority){XR_MODULE_IDENTITY_SCRIPT, NULL, consumer};
    XrXirSourceResult source = {0};
    status = source_check(context, &authority, argv[6], physical, XR_XIR_PROGRAM, catalog, NULL, &source);
    xr_xir_compile_library_catalog_free(catalog);
    xr_compile_resources_free(consumer);
    xr_compile_resources_free(physical);
    if (plain) {
        bool both = !strcmp(argv[8], "both");
        bool vm = both || !strcmp(argv[8], "vm");
        bool native = both || !strcmp(argv[8], "native");
        CHECK(vm || native);
        if (status != XR_XIR_OK) {
            CHECK(!source.checked && !source.snapshot);
            return 1;
        }
        execute_source(&source, context->resources, argv[6], argv[7], vm, native);
        return 0;
    }
    CHECK(status == XR_XIR_OK);
    cold_check_declaration(source.snapshot);

    ColdSite site = {argv[8], 0, 0, 0};
    if (!strcmp(argv[9], "first-rejected")) site = (ColdSite){argv[8], 13, 18, 38};
    else if (!strcmp(argv[9], "second-rejected")) site = (ColdSite){argv[8], 14, 19, 40};
    else if (!strcmp(argv[9], "dynamic-divisor-zero")) site = (ColdSite){argv[8], 15, 5, 5};
    else CHECK(!strcmp(argv[9], "success"));
    return execute_source_observed(&source, context->resources, argv[6], argv[7],
        true, true, cold_site, &site);
}

int main(int argc, char **argv) {
#if XR_OS_WINDOWS
    CHECK(_setmode(_fileno(stdout), _O_BINARY) >= 0);
    CHECK(_setmode(_fileno(stderr), _O_BINARY) >= 0);
#endif
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, true};
    XrXirCompileContext context = {0};
    context.limits = xr_xir_compile_default_limits();
    CHECK(xr_compile_resources_new(&limits, &context.resources) == XR_COMPILE_RESOURCE_OK);
    if (argc >= 2 && !strncmp(argv[1], "cold-", 5)) {
        int result = cold_command(&context, argc, argv);
        xr_compile_resources_release(context.resources);
        return result;
    }

    bool transitive = argc == 11 && !strcmp(argv[10], "transitive");
    bool json_parse = argc == 11 && !strcmp(argv[10], "json-parse");
    CHECK(argc == 10 || transitive || json_parse);
    bool both = !strcmp(argv[1], "both");
    bool vm = both || !strcmp(argv[1], "vm");
    bool native = both || !strcmp(argv[1], "native");
    CHECK(vm || native);
    bool disk = !strcmp(argv[2], "disk");
    bool slash = !strcmp(argv[2], "slash");
    CHECK(disk || slash || !strcmp(argv[2], "native"));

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
        provider_catalog(&context, physical, bound, argv[4], argv[9], transitive, json_parse);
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
