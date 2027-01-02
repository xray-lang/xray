/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * hirdump.c - Print and check the program tree of parsed sources
 *
 * KEY CONCEPT:
 *   The compiler reads only a part of the tree, so this tool reads all of it.
 *   It walks the syntax with the parser's own visitor and requires a node of a
 *   fitting kind for each syntax node. With --names it also asks the compiler
 *   which declaration each written name means and compares the two answers. With
 *   --packets it prints a digest of the checked code of each program, and with
 *   --functions also of each function in it, so that two builds of the compiler
 *   can be compared. Another digest covers what a check tells editors and
 *   debuggers; --facts prints that in full. --captures prints which bindings of
 *   the entry file its functions use.
 */
#include "hirdump_checked.h"
#include "api/xsource_authority.h"
#include "api/xsource_compile.h"
#include "api/xsource_paths.h"
#include "base/xfileio.h"
#include "base/xmalloc.h"
#include "base/xsha256.h"
#include "frontend/parser/xast_api.h"
#include "frontend/parser/xast_walk.h"
#include "frontend/parser/xparse.h"
#include "hir/xhir_captures.h"
#include "hir/xhir_tree.h"
#include "module/xmodule_graph.h"
#include "os/os_time.h"
#include "toolchain/xcompiler_session.h"
#include "types/xty_nominal.h"
#include "types/xty_pool.h"
#include "xir/xxir_path_prelude.h"
#include "xir/xxir_prelude_identity.h"
#include "xir/xxir_prelude_source_internal.h"
#include "xir/xxir_source.h"
#include "xir/xxir_source_corpus.h"
#include "xir/xxir_source_observed.h"
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { DUMP_PATH_LIMIT = 4096, DUMP_EXAMPLE_LIMIT = 20 };

typedef struct DumpTotals {
    uint64_t programs, unparsed, alone, modules, syntax, expressions, covered, poisoned, nodes, unresolved;
    uint64_t gaps, malformed, operators, misread;
    uint64_t accepted, accepted_unresolved, names, agreed, waiting, implied, disagreed, absent;
    uint64_t calls, calls_agreed, calls_waiting, calls_implied, calls_disagreed;
    uint64_t parse_ns, build_ns, check_ns, tree_bytes;
    uint64_t kinds[XR_HIR_NODE_KIND_COUNT];
    uint64_t types, types_elsewhere;
    uint64_t type_agreed[XR_HIR_NODE_KIND_COUNT], type_waiting[XR_HIR_NODE_KIND_COUNT];
    uint64_t type_different[XR_HIR_NODE_KIND_COUNT];
} DumpTotals;

typedef struct DumpOptions {
    const char *stdlib, *list;
    uint32_t repeat;
    bool print, names, packets, functions, facts, unresolved, waiting, quiet, kinds, captures;
} DumpOptions;

typedef struct DumpProgram {
    const DumpOptions *options;
    DumpTotals *totals;
    const char *path;
    XrCompileResources *resources;
    XrXirCompileContext context;
    XrSourcePaths paths;
    XrSourceAuthority *authority;
    XrCompilerSession *session;
    XrModuleResolver *resolver;
    XrModuleGraph *graph;
    XrHirTreeModule *modules;
    uint32_t module_count;
    AstNode *alone; /* owned when no module graph could be built */
    XrHirTree *tree;
    const XrHirTreeView *view;
    uint32_t prelude, json;
    uint32_t module; /* being walked */
    bool accepted;
} DumpProgram;

/* ---- Loading ---- */

static bool dump_import(void *owner, uint32_t module, const char *specifier, uint32_t *target) {
    DumpProgram *program = owner;
    XrModuleId id = {0};
    char *error = NULL;
    int index = -1;
    if (xr_module_resolve_import(program->resolver, &program->graph->specs[module], specifier, &id, &error) ==
        XR_MODULE_OK)
        (void)xr_compile_module_graph_find(program->graph, id.canonical, &index);
    xr_compile_resources_free(error);
    xr_compile_module_id_cleanup(&id);
    *target = (uint32_t)index;
    return index >= 0;
}

/* The modules of the graph as the tree takes them. */
static bool dump_modules(DumpProgram *program) {
    const size_t count = (size_t)program->graph->spec_count;
    XrHirTreeModule *modules = NULL;
    if (xr_compile_resources_calloc(program->resources, count, sizeof(*modules), (void **)&modules) !=
        XR_COMPILE_RESOURCE_OK)
        return false;
    xr_compile_resources_free(program->modules);
    program->modules = modules;
    program->module_count = (uint32_t)count;
    for (size_t i = 0; i < count; ++i) {
        const XrModuleSpec *spec = &program->graph->specs[i];
        modules[i] = (XrHirTreeModule){spec->canonical, spec->ast,
            spec->authority.kind == XR_MODULE_IDENTITY_STDLIB ? spec->authority.namespace_id : NULL, NULL, (uint32_t)spec->host};
        if (!spec->ast)
            return false;
    }
    return true;
}

/* A file of the library that no import brings in. */
static uint32_t dump_library_file(DumpProgram *program, const char *logical) {
    char space[16] = {0};
    const char *end = strchr(logical, '/');
    if (!end || (size_t)(end - logical) >= sizeof(space))
        return 0;
    memcpy(space, logical, (size_t)(end - logical));
    const XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_STDLIB, space, NULL};
    char *canonical = NULL, *error = NULL;
    int index = -1;
    const bool found =
        xr_compile_module_identity_from_logical(program->resources, &authority, logical, &canonical) == XR_MODULE_OK &&
        xr_compile_module_graph_include_stdlib_source(program->graph, authority.namespace_id, logical, &error) ==
            XR_MODULE_OK &&
        xr_compile_module_graph_find(program->graph, canonical, &index) == XR_MODULE_OK && index >= 0;
    xr_compile_resources_free(error);
    xr_compile_resources_free(canonical);
    return found && dump_modules(program) ? (uint32_t)index + 1 : 0;
}

/* The declarations that every program can name are part of each program here. */
static uint32_t dump_library(void *owner, uint32_t module, const char *space, const char *name,
    const XrHirTreeModule **modules, uint32_t *count) {
    DumpProgram *program = owner;
    const char *library = space ? NULL : xir_prelude_declaration_module(name);
    const bool function = !space && xir_prelude_function(name);
    (void)module;
    const char *logical = function ? xir_prelude_functions_file : xir_regex_declares(space, name) ? XIR_REGEX_LOGICAL :
        space && strchr(space, '/') ? space : NULL;
    char path[64], canonical[160];
    if (library && !strcmp(name, "Duration") && xir_library_coordinates(library, path, canonical))
        logical = path;
    if (logical) {
        const uint32_t found = dump_library_file(program, logical);
        *modules = program->modules;
        *count = program->module_count;
        return found;
    }
    char file[DUMP_PATH_LIMIT];
    (void)snprintf(file, sizeof(file), ":%s/%s.xr", library ? library : "", library ? library : "");
    for (uint32_t m = 0; library && m < *count; ++m) {
        const char *owns = program->modules[m].library, *at = strstr(program->modules[m].name, file);
        if (owns && !strcmp(owns, library) && at && !at[strlen(file)])
            return m + 1;
    }
    return library ? 0 : space ? program->json : program->prelude;
}

static bool dump_graph(DumpProgram *program) {
    XrModuleResolverConfig config = {program->paths.stdlib, xr_source_authority_lockfile(program->authority), NULL};
    char *error = NULL;
    int index = -1;
    int json = -1;
    XrModuleIdentityAuthority prelude = {XR_MODULE_IDENTITY_STDLIB, "prelude", NULL};
    XrModuleIdentityAuthority json_types = {XR_MODULE_IDENTITY_STDLIB, "json", NULL};
    bool loaded =
        xr_compile_module_resolver_new(program->resources, &config, &program->resolver) == XR_MODULE_OK &&
        xr_compile_module_graph_new(program->resources, program->session, program->resolver, &program->graph) ==
            XR_MODULE_OK &&
        xr_compile_module_graph_build(program->graph, program->paths.entry,
            xr_source_authority_entry(program->authority), &error) == XR_MODULE_OK &&
        xr_compile_module_graph_include_logical_source(program->graph, &prelude, XIR_PRELUDE_LOGICAL, NULL,
            xir_prelude_source.text, &error) == XR_MODULE_OK &&
        xr_compile_module_graph_include_logical_source(program->graph, &json_types, xir_json_types_logical, NULL,
            xir_json_types_source, &error) == XR_MODULE_OK &&
        xr_compile_module_graph_find(program->graph, xir_json_types_canonical, &json) == XR_MODULE_OK && json >= 0 &&
        xr_compile_module_graph_find(program->graph, XIR_PRELUDE_CANONICAL, &index) == XR_MODULE_OK && index >= 0;
    if (!loaded && !program->options->quiet) {
        const XrModuleSourceDiagnostic *parse = program->graph && program->graph->source_diagnostic_count ?
            program->graph->source_diagnostics : NULL;
        if (parse)
            printf("%s: not parsed: %d:%d: %s\n", program->path, parse->line, parse->column, parse->message);
        else
            printf("%s: read alone: %s\n", program->path, error ? error : "no module graph");
    }
    xr_compile_resources_free(error);
    if (!loaded)
        return false;
    program->prelude = (uint32_t)index + 1;
    program->json = (uint32_t)json + 1;
    return dump_modules(program);
}

/* A program whose imports are not here still has expressions to cover. */
static bool dump_alone(DumpProgram *program) {
    char *text = xr_file_read_all(program->path, "rb", NULL);
    bool parsed = text && (program->session ||
            xr_compile_session_new(program->resources, &program->session) == XR_COMPILE_RESOURCE_OK) &&
        xr_compile_parse_with_source(program->session, text, program->path, &program->alone) == XR_PARSE_OK &&
        xr_compile_resources_calloc(program->resources, 1, sizeof(*program->modules), (void **)&program->modules) ==
            XR_COMPILE_RESOURCE_OK;
    xr_free(text);
    if (!parsed)
        return false;
    program->modules[0] = (XrHirTreeModule){program->path, program->alone, NULL, NULL, 0};
    program->module_count = 1;
    ++program->totals->alone;
    return true;
}

static bool dump_load(DumpProgram *program) {
    XrCompileResourceLimits limits = xr_source_compile_default_resource_limits();
    XrTomlParseLimits manifest = xr_source_compile_default_manifest_limits();
    XrManifestDiagnostic manifest_diagnostic = {0};
    XrSourcePathsDiagnostic path_diagnostic = {0};
    if (xr_compile_resources_new(&limits, &program->resources) != XR_COMPILE_RESOURCE_OK)
        return false;
    program->context = (XrXirCompileContext){program->resources, xr_xir_compile_default_limits()};
    uint64_t start = xr_time_monotonic_ns();
    bool opened = xr_source_paths(program->resources, program->path, &program->paths, &path_diagnostic) ==
            XR_SOURCE_COMPILE_OK &&
        xr_source_authority_open(&program->context, program->paths.entry, NULL, &manifest, &program->authority,
            &manifest_diagnostic) == XR_MANIFEST_OK &&
        xr_compile_session_new(program->resources, &program->session) == XR_COMPILE_RESOURCE_OK;
    if (!opened && !program->options->quiet)
        printf("%s: read alone: no readable file or package manifest\n", program->path);
    bool loaded = opened && dump_graph(program);
    bool refused = program->graph && program->graph->source_diagnostic_count;
    if (!loaded && !refused)
        loaded = dump_alone(program);
    program->totals->parse_ns += xr_time_monotonic_ns() - start;
    xr_source_paths_diagnostic_free(&path_diagnostic);
    return loaded;
}

static bool dump_build(DumpProgram *program) {
    XrHirTreeInput input = {.resources = program->resources, .modules = program->modules,
        .module_count = program->module_count, .import = program->alone ? NULL : dump_import,
        .library = program->alone ? NULL : dump_library, .owner = program};
    uint64_t best = UINT64_MAX;
    XrCompileResourceStats before = {0}, after = {0};
    for (uint32_t i = 0; i < program->options->repeat; ++i) {
        xr_hir_tree_free(program->tree);
        program->tree = NULL;
        (void)xr_compile_resources_stats(program->resources, &before);
        uint64_t start = xr_time_monotonic_ns();
        XrCompileResourceStatus status = xr_hir_tree_build(&input, &program->tree);
        if (status == XR_COMPILE_RESOURCE_OK)
            status = xr_hir_tree_infer(program->tree, input.control);
        uint64_t spent = xr_time_monotonic_ns() - start;
        if (status != XR_COMPILE_RESOURCE_OK) {
            printf("%s: tree build failed with status %u\n", program->path, (unsigned)status);
            return false;
        }
        best = spent < best ? spent : best;
    }
    (void)xr_compile_resources_stats(program->resources, &after);
    program->view = xr_hir_tree_view(program->tree);
    program->totals->build_ns += best;
    program->totals->tree_bytes += after.held_bytes - before.held_bytes;
    program->totals->modules += program->view->module_count;
    program->totals->nodes += program->view->node_count;
    program->totals->unresolved += program->view->unresolved_count;
    for (uint32_t i = 0; i < program->view->node_count; ++i)
        ++program->totals->kinds[program->view->nodes[i].kind];
    return true;
}

static void dump_release(DumpProgram *program) {
    xr_hir_tree_free(program->tree);
    xr_compile_resources_free(program->modules);
    xr_program_destroy(program->alone);
    xr_compile_module_graph_free(program->graph);
    xr_compile_module_resolver_free(program->resolver);
    xr_compile_session_free(program->session);
    xr_source_authority_close(program->authority);
    xr_source_paths_free(&program->paths);
    xr_compile_resources_release(program->resources);
}

#include "hirdump_print.inc.c"
#include "hirdump_captures.inc.c"
#include "hirdump_coverage.inc.c"
#include "hirdump_types.inc.c"
#include "hirdump_facts.inc.c"
#include "hirdump_names.inc.c"

/* ---- Command line ---- */

static void dump_program(const DumpOptions *options, DumpTotals *totals, const char *path) {
    DumpProgram program = {.options = options, .totals = totals, .path = path};
    ++totals->programs;
    if (!dump_load(&program)) {
        ++totals->unparsed;
    } else if (!dump_build(&program)) {
        ++totals->malformed;
    } else {
        check_structure(&program);
        check_coverage(&program);
        if ((options->names || options->packets || options->facts) && !program.alone)
            check_names(&program);
        if (options->unresolved)
            print_unresolved(&program);
        if (options->captures)
            print_captures(&program);
        if (options->print)
            print_tree(&program);
    }
    dump_release(&program);
}

static bool dump_list(const DumpOptions *options, DumpTotals *totals) {
    FILE *file = fopen(options->list, "rb");
    if (!file) {
        fprintf(stderr, "hirdump: cannot read %s\n", options->list);
        return false;
    }
    char path[DUMP_PATH_LIMIT];
    while (fgets(path, sizeof(path), file)) {
        path[strcspn(path, "\r\n")] = 0;
        if (*path)
            dump_program(options, totals, path);
    }
    return fclose(file) == 0;
}

static void print_totals(const DumpOptions *options, const DumpTotals *t) {
    printf("programs %" PRIu64 ", not parsed %" PRIu64 ", read alone %" PRIu64 ", modules %" PRIu64 "\n",
        t->programs, t->unparsed, t->alone, t->modules);
    printf("syntax nodes %" PRIu64 ", expressions %" PRIu64 ", with a node %" PRIu64 ", poisoned %" PRIu64 "\n",
        t->syntax, t->expressions, t->covered, t->poisoned);
    printf("tree nodes %" PRIu64 ", unresolved names %" PRIu64 ", gaps %" PRIu64 ", malformed %" PRIu64
        ", operators %" PRIu64 ", misread %" PRIu64 "\n",
        t->nodes, t->unresolved, t->gaps, t->malformed, t->operators, t->misread);
    if (options->names)
        printf("accepted programs %" PRIu64 ", unresolved in them %" PRIu64 "; names compared %" PRIu64
            ", same %" PRIu64 ", names waiting %" PRIu64 ", not written %" PRIu64 ", different %" PRIu64
            ", absent %" PRIu64 "\n",
            t->accepted, t->accepted_unresolved, t->names, t->agreed, t->waiting, t->implied, t->disagreed, t->absent);
    if (options->names)
        printf("calls compared %" PRIu64 ", same arguments %" PRIu64 ", callees waiting %" PRIu64
            ", implied calls %" PRIu64 ", other arguments %" PRIu64 "\n", t->calls, t->calls_agreed, t->calls_waiting,
            t->calls_implied, t->calls_disagreed);
    if (options->names)
        print_types(t);
    printf("load %.3f ms, build %.3f ms, check %.3f ms, tree bytes %" PRIu64 "\n", (double)t->parse_ns / 1e6,
        (double)t->build_ns / 1e6, (double)t->check_ns / 1e6, t->tree_bytes);
}

/* A kind that never occurs has no evidence behind it. */
static void print_kinds(const DumpTotals *t) {
    for (uint32_t kind = 0; kind < XR_HIR_NODE_KIND_COUNT; ++kind)
        printf("kind %s %" PRIu64 "\n", xr_hir_node_kind_name(kind), t->kinds[kind]);
}

static int usage(void) {
    fputs("usage: hirdump [--print] [--names] [--packets] [--functions] [--facts] [--unresolved] [--waiting]"
        " [--captures] [--kinds] [--quiet] [--repeat N] [--list FILE] [PATH...]\n", stderr);
    return 2;
}

int main(int argc, char **argv) {
    DumpOptions options = {.repeat = 1};
    DumpTotals *totals = calloc(1, sizeof(*totals));
    if (!totals)
        return 2;
    int first = 1;
    for (; first < argc && !strncmp(argv[first], "--", 2); ++first) {
        const char *name = argv[first];
        if (!strcmp(name, "--print")) options.print = true;
        else if (!strcmp(name, "--names")) options.names = true;
        else if (!strcmp(name, "--packets")) options.packets = true;
        else if (!strcmp(name, "--functions")) options.packets = options.functions = true;
        else if (!strcmp(name, "--facts")) options.facts = true;
        else if (!strcmp(name, "--unresolved")) options.unresolved = true;
        else if (!strcmp(name, "--waiting")) options.names = options.waiting = true;
        else if (!strcmp(name, "--quiet")) options.quiet = true;
        else if (!strcmp(name, "--kinds")) options.kinds = true;
        else if (!strcmp(name, "--captures")) options.captures = true;
        else if (!strcmp(name, "--repeat") && first + 1 < argc)
            options.repeat = (uint32_t)strtoul(argv[++first], NULL, 10);
        else if (!strcmp(name, "--list") && first + 1 < argc) options.list = argv[++first];
        else {
            free(totals);
            return usage();
        }
    }
    if ((first == argc && !options.list) || !options.repeat) {
        free(totals);
        return usage();
    }
    bool read = !options.list || dump_list(&options, totals);
    for (int i = first; i < argc; ++i)
        dump_program(&options, totals, argv[i]);
    print_totals(&options, totals);
    if (options.kinds)
        print_kinds(totals);
    bool passed = read && totals->programs > totals->unparsed && !totals->gaps && !totals->malformed &&
        !totals->misread && !totals->disagreed && !totals->absent && !totals->calls_disagreed &&
        !totals->accepted_unresolved && !types_differ(totals);
    free(totals);
    return passed ? 0 : 1;
}
