/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lir_written_library.c - A package keeps what the compiler wrote for its types
 *
 * The provider is checked, encoded, decoded and served without its source. A
 * program then uses a function that the provider's package has, a function of
 * the same type that the package does not have, a function that names places
 * with `ref`, and generic functions of the package for types of its own. One of
 * them compares values, and its failure shows them.
 */
#include "lir_catalog_execution.h"

enum { MODULE_LIMIT = 16, NAME_LIMIT = 512 };

typedef struct ModuleName {
    char text[NAME_LIMIT];
} ModuleName;

/* An identity ends in its path, or in the name of a module without a file. */
static XrXirLibraryModuleInput module_input(const XrXirSourceModule *module, ModuleName *name, const char *scripts,
    const char *stdlib) {
    CHECK(module->name_length < NAME_LIMIT);
    memcpy(name->text, module->name, module->name_length);
    name->text[module->name_length] = 0;
    const char *last = strrchr(name->text, ':') + 1;
    if (!strncmp(name->text, "memory-", 7))
        return (XrXirLibraryModuleInput){{XR_MODULE_IDENTITY_MEMORY, last, NULL}, NULL};
    if (!strncmp(name->text, "stdlib-", 7))
        return (XrXirLibraryModuleInput){{XR_MODULE_IDENTITY_STDLIB, "prelude", stdlib}, last};
    return (XrXirLibraryModuleInput){{XR_MODULE_IDENTITY_SCRIPT, NULL, scripts}, last};
}

static uint32_t written_modules(const XrXirModule *module) {
    uint32_t count = 0;
    for (uint32_t m = 0; m < module->declarations->module_count; ++m)
        count += module->declarations->modules[m].lexical_scope != 0;
    return count;
}

static XrXirStatus check(const XrXirCompileContext *context, const char *scripts, const char *stdlib,
    const char *logical, const char *source, XrXirLinkageKind kind, const XrXirLibraryCatalog *catalog,
    XrXirSourceResult *result) {
    const XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_SCRIPT, NULL, scripts};
    const XrXirSourceText text = {logical, source, strlen(source)};
    char entry[NAME_LIMIT];
    CHECK((size_t)snprintf(entry, sizeof(entry), "%s/%s", scripts, logical) < sizeof(entry));
    return source_check(context, &authority, entry, stdlib, kind, catalog, &text, result);
}

int main(int argc, char **argv) {
    CHECK(argc == 3);
    const char *scripts = argv[1], *stdlib = argv[2];
    const XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, false};
    XrCompileResources *resources = NULL;
    CHECK(xr_compile_resources_new(&limits, &resources) == XR_COMPILE_RESOURCE_OK);
    const XrXirCompileContext context = {resources, xr_xir_compile_default_limits()};
    static const char provider[] =
        "export enum Level { Low, High }\n"
        "export enum Unused { First, Second }\n"
        "enum Hidden { One, Two }\n"
        "export fn hidden() -> string { return \"${Hidden.Two}\" }\n"
        "export fn named(level: Level) -> string { return level.name }\n"
        "export fn marked(text: string) -> string {\n"
        "    var parts = [text, \"?\"]\n"
        "    var last = ref parts[1]\n"
        "    last = \"!\"\n"
        "    const first = ref parts[0]\n"
        "    return first + parts[1]\n"
        "}\n"
        "export fn joined<T>(first: T, second: T, text: fn(T) -> string) -> string {\n"
        "    return text(first) + \"+\" + text(second)\n"
        "}\n"
        "export fn same<T: Equal>(first: T, second: T) throws(TestFailure) { expectEqual(first, second, \"same\") }\n"
        "export fn hiddenSame() throws(TestFailure) { expectEqual(Hidden.One, Hidden.Two) }\n";
    XrXirSourceResult source = {0};
    CHECK(check(&context, scripts, stdlib, "library.xr", provider, XR_XIR_LIBRARY, NULL, &source) == XR_XIR_OK);
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(source.checked, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_source_result_free(&source);
    XrXirArtifact *decoded = NULL;
    CHECK(xr_xir_compile_checked_read(&context, packet.bytes, packet.length, &decoded, NULL) == XR_XIR_OK);
    const XrXirModule *module = xr_xir_compile_artifact_module(decoded);
    const uint32_t count = module->declarations->module_count;
    CHECK(count <= MODULE_LIMIT && written_modules(module) == 2);
    XrXirLibraryModuleInput bindings[MODULE_LIMIT];
    ModuleName names[MODULE_LIMIT];
    for (uint32_t m = 0; m < count; ++m)
        bindings[m] = module_input(&module->declarations->modules[m], &names[m], scripts, stdlib);
    XrXirLibraryInput input = {.packet = packet.bytes, .length = packet.length, .modules = bindings, .module_count = count};
    xr_sha256(packet.bytes, packet.length, input.sha256);
    XrXirLibraryCatalog *catalog = NULL;
    CHECK(xr_xir_compile_library_catalog_new_v2(&context, &input, 1, &catalog) == XR_XIR_OK);
    xr_xir_compile_artifact_free(decoded);
    xr_xir_compile_checked_packet_free(&packet);

    static const char consumer[] =
        "import { Level, Unused, hidden, hiddenSame, marked, named, joined, same } from \"./library\"\n"
        "enum Own { Here, There }\n"
        "enum Compared { Left, Right }\n"
        "fn failure(action: fn() throws(TestFailure)) -> string {\n"
        "    try { action() } catch (failed: TestFailure) {\n"
        "        return match (failed) { TestFailure.Failed { message, line, column } => message }\n"
        "    }\n"
        "    return \"passed\"\n"
        "}\n"
        "assert(hidden() == \"Hidden.Two\")\n"
        "assert(marked(\"a\") == \"a!\")\n"
        "assert(named(Level.High) == \"High\" && Level.Low.name == \"Low\")\n"
        "assert(\"${Level.Low}\" == \"Level.Low\")\n"
        "assert(\"${Unused.Second} ${Unused.First.name}\" == \"Unused.Second First\")\n"
        "assert(joined<Own>(Own.Here, Own.There, (own: Own) => own.toString()) == \"Own.Here+Own.There\")\n"
        "assert(failure(() => hiddenSame()) == \"Hidden.One != Hidden.Two\")\n"
        "assert(failure(() => same(Compared.Left, Compared.Right)) == \"same: Compared.Left != Compared.Right\")\n"
        "assert(failure(() => same([1], [2, 3])) == \"same: [1] != [2, 3]\")\n"
        "assert(failure(() => same(\"a\", \"a\")) == \"passed\")\n";
    CHECK(check(&context, scripts, stdlib, "consumer.xr", consumer, XR_XIR_PROGRAM, catalog, &source) == XR_XIR_OK);
    /* Two came with the package. The rest is the text of four enums and one name. */
    CHECK(written_modules(xr_xir_compile_artifact_module(source.checked)) == 7);
    CHECK(xr_xir_compile_artifact_verify(source.checked, NULL) == XR_XIR_OK);
    execute_source(&source, resources, "consumer.xr", NULL, true, false);
    xr_xir_compile_library_catalog_free(catalog);
    xr_compile_resources_release(resources);
    puts("a package keeps what the compiler wrote for its types");
    return 0;
}
