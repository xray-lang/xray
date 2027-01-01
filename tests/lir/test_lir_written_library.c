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
#include "types/xty_pool.h"
#include "xir/xxir_construction_internal.h"
#include "../unit/xir/xir_declarations_fixture.h"
#include "xir/xxir_internal.h"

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

/* Use copies of the decoded facts and storage table. A name or a Cell
 * element cannot supply the authority of the owning module. */
static void slot_guards(const XrXirCompileContext *context, const XrXirArtifact *decoded) {
    XrXirModule module = *xr_xir_compile_artifact_module(decoded);
    XrXirDeclarations declarations = *module.declarations;
    XrXirConstruction construction = *xr_xir_compile_artifact_construction(decoded);
    XrXirSlot slots[16];
    XrXirSlotFact facts[16];
    CHECK(declarations.slot_count == construction.slots.count && declarations.slot_count <= 16);
    memcpy(slots, declarations.slots, declarations.slot_count * sizeof(*slots));
    memcpy(facts, construction.slots.rows, declarations.slot_count * sizeof(*facts));
    declarations.slots = slots;
    construction.slots.rows = facts;
    module.declarations = &declarations;
    uint32_t pair = 0;
    while (pair < declarations.slot_count &&
        (facts[pair].name_length != 4 || memcmp(facts[pair].name, "pair", 4))) ++pair;
    CHECK(pair < declarations.slot_count && slots[pair].mutable && !facts[pair].exported);
    CHECK(xr_xir_type_is_fixed_array(module.types, slots[pair].type));
    CHECK(xir_construction_verify(context, &module, &construction, NULL) == XR_XIR_OK);
    --construction.slots.count;
    CHECK(xir_construction_verify(context, &module, &construction, NULL) == XR_XIR_BAD_STRUCTURE);
    ++construction.slots.count;
    facts[pair].slot = (pair + 1) % declarations.slot_count;
    CHECK(xir_construction_verify(context, &module, &construction, NULL) == XR_XIR_BAD_STRUCTURE);
    facts[pair].slot = pair;
    facts[pair].exported = 1;
    CHECK(xir_construction_verify(context, &module, &construction, NULL) == XR_XIR_BAD_STRUCTURE);
    facts[pair].exported = 0;
    XrXirSlot saved = slots[pair];
    slots[pair].module = declarations.module_count;
    CHECK(xir_construction_verify(context, &module, &construction, NULL) == XR_XIR_BAD_STRUCTURE);
    slots[pair] = saved;
    XrXirTypes types = *module.types;
    XrXirTypeNode *nodes = malloc((types.count + 1) * sizeof(*nodes));
    CHECK(nodes);
    memcpy(nodes, types.nodes, types.count * sizeof(*nodes));
    types.nodes = nodes;
    uint32_t added = types.count++;
    nodes[added] = (XrXirTypeNode){.kind = XR_XIR_TYPE_CELL, .element = saved.type};
    slots[pair].type = (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + added);
    CHECK(xir_fixture_declarations_verify(context, &declarations, &types, module.function_count,
        module.linkage_kind, NULL) == XR_XIR_BAD_TYPE);
    slots[pair] = saved;
    CHECK(xir_fixture_declarations_verify(context, &declarations, &types, module.function_count,
        module.linkage_kind, NULL) == XR_XIR_OK);
    nodes[added] = (XrXirTypeNode){.kind = XR_XIR_TYPE_ATOMIC, .element = XR_XIR_STRING};
    CHECK(xr_xir_compile_type_descriptors_verify(context, &types) == XR_XIR_BAD_TYPE);
    nodes[added] = (XrXirTypeNode){.kind = XR_XIR_TYPE_TASK, .element = XR_XIR_BOOL, .result = XR_XIR_BOOL};
    CHECK(xr_xir_compile_type_descriptors_verify(context, &types) == XR_XIR_BAD_TYPE);
    nodes[added] = (XrXirTypeNode){.kind = XR_XIR_TYPE_FIXED_ARRAY, .element = XR_XIR_STRING, .parameter_count = 2};
    CHECK(xr_xir_compile_type_descriptors_verify(context, &types) == XR_XIR_BAD_TYPE);
    --types.count;
    CHECK(xr_xir_compile_type_descriptors_verify(context, &types) == XR_XIR_OK);
    free(nodes);
}

int main(int argc, char **argv) {
    CHECK(argc == 3);
    const char *scripts = argv[1], *stdlib = argv[2];
    const XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, false};
    XrCompileResources *resources = NULL;
    CHECK(xr_compile_resources_new(&limits, &resources) == XR_COMPILE_RESOURCE_OK);
    const XrXirCompileContext context = {resources, xr_xir_compile_default_limits()};
    static const char provider[] =
        "const flag=Atomic(true)\n"
        "const ratioBox=Atomic(1.25)\n"
        "export fn flip()->bool{flag.store(false);ratioBox.store(3.5);return flag.load()}\n"
        "export fn flagValue()->bool{return flag.load()}\n"
        "export fn ratioValue()->f64{return ratioBox.load()}\n"
        "export fn atomicSteps()->bool{\n"
        "    const counter=Atomic(10)\n"
        "    counter.add(2)\n"
        "    counter.sub(1)\n"
        "    if(counter.fetchSub(2,Ordering.Relaxed)!=11){return false}\n"
        "    if(counter.swap(15)!=9){return false}\n"
        "    var (old,changed)=counter.compareExchange(15,3)\n"
        "    const ready=Atomic(false)\n"
        "    return old==15 && changed && counter.toString()==\"3\" && !ready.toggle() && ready.load()\n"
        "}\n"
        "fn makeString()->string{return \"passed\"}\n"
        "fn makeBool()->bool{return true}\n"
        "const ticket=go makeString()\n"
        "const checkTicket=go makeBool()\n"
        "export fn delivered()->string{return await ticket}\n"
        "export fn checkedTicket()->bool{return await checkTicket}\n"
        "struct Item{label:string}\n"
        "var recordPair:[Item;2]=[Item{label:\"one\"},Item{label:\"two\"}]\n"
        "export main fn recordValue()->string{return recordPair[1].label}\n"
        "export main fn replaceRecords(s:string){recordPair=[Item{label:\"more\"},Item{label:s}]}\n"
        "export const small:i8=7\n"
        "var narrow:i16=5\nvar ratio:f64=1.25\nvar letter:rune='A'\n"
        "var pair:[i64;2]=[11,12]\nvar selection:string|i64=\"first\"\n"
        "export main fn update(s:string){narrow=8;ratio=3.5;letter='界';pair=[21,22];selection=s}\n"
        "export main fn number()->i16{return narrow}\n"
        "export main fn fraction()->f64{return ratio}\n"
        "export main fn symbol()->rune{return letter}\n"
        "export main fn second()->i64{return pair[1]}\n"
        "export main fn selected()->string{const v=selection;if(v is string){return v};return \"other\"}\n"
        "export main fn reset(){selection=10}\n"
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
    slot_guards(&context, decoded);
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

    static const char *const hidden[] = {"pair", "recordPair", "flag", "ticket"};
    for (size_t i = 0; i < sizeof(hidden) / sizeof(hidden[0]); ++i) {
        char private_read[128];
        int n = snprintf(private_read, sizeof(private_read),
            "import { %s } from \"./library\"\nconst leak=%s\n", hidden[i], hidden[i]);
        CHECK(n > 0 && (size_t)n < sizeof(private_read));
        CHECK(check(&context, scripts, stdlib, "private.xr", private_read, XR_XIR_PROGRAM,
            catalog, &source) == XR_XIR_BAD_STRUCTURE);
        CHECK(!source.checked && !source.snapshot);
    }
    static const char consumer[] =
        "@entry(main)\n"
        "import { atomicSteps } from \"./library\"\n"
        "import { flip, flagValue, ratioValue } from \"./library\"\n"
        "import { delivered, checkedTicket } from \"./library\"\n"
        "import { recordValue, replaceRecords } from \"./library\"\n"
        "import { small, number, fraction, symbol, second, selected, reset, update } from \"./library\"\n"
        "import { Level, Unused, hidden, hiddenSame, marked, named, joined, same } from \"./library\"\n"
        "enum Own { Here, There }\n"
        "enum Compared { Left, Right }\n"
        "fn failure(action: fn() throws(TestFailure)) -> string {\n"
        "    try { action() } catch (failed: TestFailure) {\n"
        "        return match (failed) { TestFailure.Failed { message, line, column } => message }\n"
        "    }\n"
        "    return \"passed\"\n"
        "}\n"
        "fn observer()->main fn()->bool{return () => (number()==8 && fraction()==3.5 && symbol()=='界' && second()==22)}\n"
        "const changed=observer()\n"
        "assert(flagValue() && ratioValue()==1.25)\n"
        "assert(!flip())\n"
        "assert(!flagValue() && ratioValue()==3.5)\n"
        "assert(atomicSteps())\n"
        "assert(delivered()==\"passed\")\n"
        "assert(checkedTicket())\n"
        "assert(recordValue()==\"two\")\n"
        "replaceRecords(\"some\"+\"thing\")\n"
        "assert(recordValue()==\"something\")\n"
        "assert(small==7 && number()==5 && fraction()==1.25 && symbol()=='A' && second()==12)\n"
        "assert(!changed())\n"
        "assert(selected()==\"first\")\nreset()\nassert(selected()==\"other\")\n"
        "update(\"cat\"+\"fish\")\n"
        "assert(small==7 && changed())\n"
        "assert(selected()==\"catfish\")\n"
        "assert(hidden() == \"Hidden.Two\")\n"
        "assert(marked(\"a\") == \"a!\")\n"
        "assert(named(Level.High) == \"High\" && Level.Low.name == \"Low\")\n"
        "assert(\"${Level.Low}\" == \"Level.Low\")\n"
        "assert(\"${Unused.Second} ${Unused.First.name}\" == \"Unused.Second First\")\n"
        "assert(joined<Own>(Own.Here, Own.There, (own: Own) => own.toString()) == \"Own.Here+Own.There\")\n"
        "assert(failure(() => hiddenSame()) == \"Hidden.One != Hidden.Two\")\n"
        "assert(failure(() => same(Own.Here, Own.There)) == \"same: Own.Here != Own.There\")\n"
        "assert(\"${Own.There}\" == \"Own.There\")\n"
        "assert(failure(() => same(Compared.Left, Compared.Right)) == \"same: Compared.Left != Compared.Right\")\n"
        "assert(failure(() => same([1], [2, 3])) == \"same: [1] != [2, 3]\")\n"
        "assert(failure(() => same(\"a\", \"a\")) == \"passed\")\n";
    CHECK(check(&context, scripts, stdlib, "consumer.xr", consumer, XR_XIR_PROGRAM, catalog, &source) == XR_XIR_OK);
    /* Two came with the package. The rest is the text of four enums and one name. */
    CHECK(written_modules(xr_xir_compile_artifact_module(source.checked)) == 7);
    CHECK(xir_artifact_verify(source.checked, NULL, NULL) == XR_XIR_OK);
    execute_source(&source, resources, "consumer.xr", NULL, true, false);
    xr_xir_compile_library_catalog_free(catalog);
    xr_compile_resources_release(resources);
    puts("a package keeps what the compiler wrote for its types");
    return 0;
}
