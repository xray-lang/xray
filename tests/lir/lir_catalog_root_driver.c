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
#include "xir/xxir_core_source_identity.h"

typedef struct CatalogPath {
    const char *namespace_id;
    const char *logical;
} CatalogPath;

static const CatalogPath parse_paths[] = {
    {"time", "time/catalog_count.xr"},
    {"json", "json/scalar-document-decoding.xr"},
    {"json", "json/object-field-decoding.xr"},
    {"json", "json/number-decoding.xr"},
    {"json", "json/float-decoding.xr"},
    {"json", "json/string-decoding.xr"},
    {"json", "json/syntax.xr"},
    {"json", "json/lexical-string.xr"},
    {"json", "json/types.xr"},
    {"prelude", "prelude/builtin_symbols.def"},
    {"json", "json/dynamic-document.xr"},
    {"json", "json/value.xr"},
    {"json", "json/path-require.xr"},
};
enum { parse_path_count = sizeof(parse_paths) / sizeof(*parse_paths) - 1 };

/* A package carries the functions that the compiler wrote for its types. Such
 * a module is named after its text, so a closure cannot list it. */
enum { catalog_written_limit = 8, catalog_written_name = 40,
    catalog_written_prefix = sizeof("memory-module-v1:id=40:") - 1 };
static bool catalog_written(const XrXirSourceModule *module) {
    static const char name[] = "memory-module-v1:id=40:written-";
    return module->name_length == catalog_written_prefix + catalog_written_name && !memcmp(module->name, name, sizeof(name) - 1);
}
static size_t catalog_written_count(const XrXirModule *module) {
    size_t count = 0;
    for (uint32_t m = 0; m < module->declarations->module_count; ++m)
        count += catalog_written(&module->declarations->modules[m]);
    CHECK(count <= catalog_written_limit);
    return count;
}

static void bind_catalog_paths(const XrXirCompileContext *context, const XrXirModule *module,
    const CatalogPath *paths, size_t count, const char *physical, const char *bound,
    XrXirLibraryModuleInput *bindings) {
    for (size_t i = 0; i < count; ++i) {
        const bool file = paths[i].logical != NULL;
        XrModuleIdentityKind kind = file ? XR_MODULE_IDENTITY_STDLIB : XR_MODULE_IDENTITY_MEMORY;
        XrModuleIdentityAuthority origin = {kind, paths[i].namespace_id, file ? physical : NULL};
        XrModuleIdentityAuthority binding = {kind, paths[i].namespace_id, file ? bound : NULL};
        char *canonical = NULL;
        CHECK(xr_compile_module_identity_from_logical(context->resources, &origin, paths[i].logical,
            &canonical) == XR_MODULE_OK);
        for (size_t ordinal = 0; ordinal < module->declarations->module_count; ++ordinal) {
            const XrXirSourceModule *actual = &module->declarations->modules[ordinal];
            if (actual->name_length == strlen(canonical) &&
                !memcmp(actual->name, canonical, actual->name_length))
                bindings[ordinal] = (XrXirLibraryModuleInput){binding, paths[i].logical};
        }
        xr_compile_resources_free(canonical);
    }
    static char names[catalog_written_limit][catalog_written_name + 1];
    for (size_t i = 0, written = 0; i < module->declarations->module_count; ++i) {
        const XrXirSourceModule *actual = &module->declarations->modules[i];
        if (!catalog_written(actual)) continue;
        memcpy(names[written], actual->name + catalog_written_prefix, catalog_written_name);
        bindings[i] = (XrXirLibraryModuleInput){{XR_MODULE_IDENTITY_MEMORY, names[written++], NULL}, NULL};
    }
    for (size_t i = 0; i < module->declarations->module_count; ++i) {
        if (!bindings[i].authority.namespace_id) {
            const XrXirSourceModule *actual = &module->declarations->modules[i];
            fprintf(stderr, "No Catalog binding for %.*s\n", (int)actual->name_length, actual->name);
        }
        CHECK(bindings[i].authority.namespace_id);
    }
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
    static const CatalogPath time_paths[] = {
        {"time", "time/catalog_count.xr"},
        {"time", "time/catalog_leaf.xr"},
    };
    const CatalogPath *paths = json_parse ? parse_paths : time_paths;
    size_t count = json_parse ? parse_path_count : transitive ? 2 : 1;
    CHECK(module && module->declarations && module->declarations->module_count == count);
    XrXirLibraryModuleInput bindings[sizeof(parse_paths) / sizeof(*parse_paths)] = {0};
    bind_catalog_paths(context, module, paths, count, physical, bound, bindings);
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

static const char assertion_module[] = "time/cold_assertion.xr";
static const CatalogPath cold_stringable_paths[] = {
    {"time", "time/stringable_provider.xr"},
    {"time", "time/time.xr"},
    {"prelude", "prelude/builtin_symbols.def"},
};

static const CatalogPath cold_object_paths[] = {
    {"json", "json/object_cold_root.xr"},
    {"json", "json/json/integer-object-decoding.xr"},
    {"json", "json/json/scalar-object-decoding.xr"},
    {"json", "json/json/string-encoding.xr"},
    {"json", "json/json/string-decoding.xr"},
    {"json", "json/json/syntax.xr"},
    {"json", "json/json/number-decoding.xr"},
    {"json", "json/json/lexical-string.xr"},
    {"prelude", "prelude/builtin_symbols.def"},
};

static const CatalogPath cold_dynamic_paths[] = {
    {"json", "json/dynamic-document.xr"},
    {"json", "json/float-decoding.xr"},
    {"json", "json/syntax.xr"},
    {"json", "json/string-decoding.xr"},
    {"json", "json/lexical-string.xr"},
    {"json", "json/number-decoding.xr"},
    {"json", "json/types.xr"},
    {"json", "json/value.xr"},
    {"prelude", "prelude/builtin_symbols.def"},
    {"json", "json/path-require.xr"},
};

static const CatalogPath cold_merge_provider = {"json", "json/merge-rest.xr"};
static const CatalogPath cold_generic_merge_provider = {"json", "json/generic_merge_reader.xr"};

/* The producer installs a copy of the core assertion source under the
 * receiving module identity. Bind that exact dependency in the cold packet. */
static void cold_merge_core_namespace(const XrXirCompileContext *context, const char *physical,
    const CatalogPath *provider, char *name, size_t capacity) {
    XrModuleIdentityAuthority file = {XR_MODULE_IDENTITY_STDLIB, provider->namespace_id, physical};
    XrModuleIdentityAuthority core = {XR_MODULE_IDENTITY_MEMORY, XIR_CORE_SOURCE_NAMESPACE, NULL};
    char *identities[2] = {NULL, NULL};
    CHECK(xr_compile_module_identity_from_logical(context->resources, &file, provider->logical,
        &identities[0]) == XR_MODULE_OK);
    CHECK(xr_compile_module_identity_from_logical(context->resources, &core, NULL, &identities[1]) == XR_MODULE_OK);
    static const char prefix[] = "xray-core-copy-v1.";
    static const char hex[] = "0123456789abcdef";
    CHECK(sizeof(prefix) + 1 + 2 * (strlen(identities[0]) + strlen(identities[1])) <= capacity);
    memcpy(name, prefix, sizeof(prefix) - 1);
    size_t at = sizeof(prefix) - 1;
    for (size_t part = 0; part < 2; ++part) {
        if (part) name[at++] = '.';
        for (const unsigned char *byte = (const unsigned char *)identities[part]; *byte; ++byte) {
            name[at++] = hex[*byte >> 4];
            name[at++] = hex[*byte & 15];
        }
        xr_compile_resources_free(identities[part]);
    }
    name[at] = '\0';
}

static const CatalogPath cold_rest_parse_paths[] = {
    {"json", "json/record-with-rest.xr"},
    {"json", "json/dynamic-document.xr"},
    {"json", "json/scalar-document-decoding.xr"},
    {"json", "json/object-field-decoding.xr"},
    {"json", "json/number-decoding.xr"},
    {"json", "json/float-decoding.xr"},
    {"json", "json/string-decoding.xr"},
    {"json", "json/syntax.xr"},
    {"json", "json/lexical-string.xr"},
    {"json", "json/types.xr"},
    {"json", "json/value.xr"},
    {"prelude", "prelude/builtin_symbols.def"},
};

static const CatalogPath cold_edit_paths[] = {
    {"json", "json/path-editing.xr"},
    {"json", "json/types.xr"},
    {"json", "json/value.xr"},
};

static const CatalogPath cold_encode_paths[] = {
    {"json", "json/dynamic-encoding.xr"},
    {"json", "json/types.xr"},
    {"json", "json/float-encoding.xr"},
    {"json", "json/string-encoding.xr"},
    {"json", "json/typed-encoding.xr"},
    {"json", "json/value.xr"},
    {"prelude", "prelude/builtin_symbols.def"},
    {"json", "json/public_generic_encode_provider.xr"},
    {"json", "json/public_generic_record_encode_provider.xr"},
};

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
    const char *entry, const char *output, bool json, size_t count) {
    XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_STDLIB, json ? "json" : "time", root};
    XrXirSourceResult source = {0};
    CHECK(source_check(context, &authority, entry, root, XR_XIR_LIBRARY, NULL, NULL, &source) == XR_XIR_OK);
    const XrXirModule *module = xr_xir_compile_artifact_module(source.checked);
    CHECK(module && module->declarations);
    count += catalog_written_count(module);
    if (module->declarations->module_count != count) {
        fprintf(stderr, "Cold module count is %u, expected %zu\n", module->declarations->module_count, count);
        for (uint32_t m = 0; m < module->declarations->module_count; ++m)
            fprintf(stderr, "  %.*s\n", (int)module->declarations->modules[m].name_length,
                module->declarations->modules[m].name);
    }
    CHECK(module->declarations->module_count == count);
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
    const bool produce_stringable = !strcmp(argv[1], "cold-produce-stringable");
    const bool produce_object = !strcmp(argv[1], "cold-produce-object");
    const bool produce_dynamic = !strcmp(argv[1], "cold-produce-dynamic");
    const bool produce_class_encode = !strcmp(argv[1], "cold-produce-generic-class-encode");
    const bool produce_record_encode = produce_class_encode || !strcmp(argv[1], "cold-produce-generic-record-encode");
    const bool produce_generic_encode = produce_record_encode || !strcmp(argv[1], "cold-produce-generic-encode");
    const bool produce_encode = produce_generic_encode || !strcmp(argv[1], "cold-produce-encode");
    const bool produce_parse = !strcmp(argv[1], "cold-produce-parse");
    const bool produce_generic_path = !strcmp(argv[1], "cold-produce-generic-path");
    const bool produce_path_forwarder = !strcmp(argv[1], "cold-produce-path-forwarder");
    const bool produce_class_model_forwarder = !strcmp(argv[1], "cold-produce-class-model-forwarder");
    const bool produce_class_forwarder = !strcmp(argv[1], "cold-produce-class-forwarder") ||
        produce_path_forwarder || produce_class_model_forwarder;
    const bool produce_rest_forwarder = !strcmp(argv[1], "cold-produce-rest-forwarder");
    const bool produce_require = !strcmp(argv[1], "cold-produce-require");
    const bool produce_edit = !strcmp(argv[1], "cold-produce-edit");
    const bool produce_generic_merge = !strcmp(argv[1], "cold-produce-generic-merge");
    const bool produce_merge = produce_generic_merge || !strcmp(argv[1], "cold-produce-merge");
    const bool produce_rest_parse = !strcmp(argv[1], "cold-produce-rest-parse");
    const bool produce = produce_stringable || produce_object || produce_dynamic || produce_encode || produce_parse ||
        produce_generic_path || produce_class_forwarder || produce_rest_forwarder || produce_require || produce_edit ||
        produce_merge || produce_rest_parse || !strcmp(argv[1], "cold-produce");
    const bool stringable = !strcmp(argv[1], "cold-stringable");
    const bool format = !strcmp(argv[1], "cold-format");
    const bool object = !strcmp(argv[1], "cold-object");
    const bool dynamic = !strcmp(argv[1], "cold-dynamic");
    const bool class_encode = !strcmp(argv[1], "cold-generic-class-encode");
    const bool record_encode = class_encode || !strcmp(argv[1], "cold-generic-record-encode");
    const bool generic_encode = record_encode || !strcmp(argv[1], "cold-generic-encode");
    const bool encode = generic_encode || !strcmp(argv[1], "cold-encode");
    const bool parse = !strcmp(argv[1], "cold-parse");
    const bool generic_path = !strcmp(argv[1], "cold-generic-path");
    const bool parse_family = parse || produce_parse || generic_path || produce_generic_path;
    const bool path_forwarder = !strcmp(argv[1], "cold-path-forwarder") || produce_path_forwarder;
    const bool class_model_forwarder = !strcmp(argv[1], "cold-class-model-forwarder") || produce_class_model_forwarder;
    const bool class_forwarder = !strcmp(argv[1], "cold-class-forwarder") || produce_class_forwarder ||
        path_forwarder || class_model_forwarder;
    const bool rest_forwarder = !strcmp(argv[1], "cold-rest-forwarder") || produce_rest_forwarder;
    const bool require_path = !strcmp(argv[1], "cold-require");
    const bool required_reader = require_path || produce_require;
    const bool edit_path = !strcmp(argv[1], "cold-edit");
    const bool path_editor = edit_path || produce_edit;
    const bool generic_merge = !strcmp(argv[1], "cold-generic-merge");
    const bool merge_rest = generic_merge || !strcmp(argv[1], "cold-merge");
    const bool json_merge = merge_rest || produce_merge;
    const bool rest_parse = !strcmp(argv[1], "cold-rest-parse");
    const bool rest_parser = rest_parse || produce_rest_parse;
    const bool json = object || dynamic || encode || parse_family || path_editor || json_merge ||
        rest_parser || require_path || produce_object || produce_dynamic || produce_encode ||
        produce_require || class_forwarder || rest_forwarder;
    const CatalogPath *paths = stringable ? cold_stringable_paths :
        rest_parser ? cold_rest_parse_paths : path_editor ? cold_edit_paths : object || produce_object ? cold_object_paths :
        encode || produce_encode ? cold_encode_paths : parse_family ? parse_paths + 1 : cold_dynamic_paths;
    const size_t dynamic_count = sizeof(cold_dynamic_paths) / sizeof(*cold_dynamic_paths);
    size_t module_count = stringable || produce_stringable ? sizeof(cold_stringable_paths) / sizeof(*cold_stringable_paths) :
        rest_parser ? sizeof(cold_rest_parse_paths) / sizeof(*cold_rest_parse_paths) :
        json_merge ? (generic_merge || produce_generic_merge ? 7 : 6) :
        path_editor ? sizeof(cold_edit_paths) / sizeof(*cold_edit_paths) :
        object || produce_object ? sizeof(cold_object_paths) / sizeof(*cold_object_paths) :
        encode || produce_encode ? sizeof(cold_encode_paths) / sizeof(*cold_encode_paths) -
            !(generic_encode || produce_generic_encode) - !(record_encode || produce_record_encode) :
        parse_family ? (size_t)(parse_path_count - 1 + (generic_path || produce_generic_path)) :
        json ? (required_reader ? dynamic_count : dynamic_count - 1) : 1;
    CatalogPath forwarder_paths[parse_path_count + 2];
    if (class_forwarder) {
        module_count = parse_path_count + path_forwarder;
        memcpy(forwarder_paths, parse_paths + 1, (module_count - 1) * sizeof(*forwarder_paths));
        forwarder_paths[module_count - 1] = (CatalogPath){"json", "json/generic-forward.xr"};
        if (class_model_forwarder) {
            forwarder_paths[module_count++] = (CatalogPath){"json", "json/class-array-models.xr"};
            forwarder_paths[module_count++] = (CatalogPath){"json", "json/class-array-package.xr"};
        }
        paths = forwarder_paths;
    }
    CatalogPath rest_forwarder_paths[sizeof(cold_rest_parse_paths) / sizeof(*cold_rest_parse_paths) + 1];
    if (rest_forwarder) {
        module_count = sizeof(rest_forwarder_paths) / sizeof(*rest_forwarder_paths);
        memcpy(rest_forwarder_paths, cold_rest_parse_paths, sizeof(cold_rest_parse_paths));
        rest_forwarder_paths[module_count - 1] = (CatalogPath){"json", "json/generic-forward.xr"};
        paths = rest_forwarder_paths;
    }
    const bool map = !strcmp(argv[1], "cold-map");
    const bool reject_map = !strcmp(argv[1], "cold-reject-map");
    const bool plain = stringable || format || object || dynamic || encode || parse || generic_path || class_forwarder || rest_forwarder ||
        require_path || edit_path || merge_rest || rest_parse || map;
    const bool execute = plain || !strcmp(argv[1], "cold-execute");
    const bool reject = !strcmp(argv[1], "cold-reject");
    const bool reject_digest = !strcmp(argv[1], "cold-reject-digest");
    CHECK((produce && argc == 5) || (execute && argc == (plain ? 9 : 10)) ||
        ((reject || reject_digest || reject_map) && argc == 5));
    XrOsIoPolicy policy = xr_compile_io_policy(context->resources);
    char *physical = NULL;
    CHECK(xr_realpath_owned(&policy, argv[2], &physical) == XR_OS_IO_OK);
    if (produce) {
        cold_produce(context, physical, argv[3], argv[4], json, module_count);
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
    const char *logical = format ? "time/plain_scalar_format.xr" : (map || reject_map) ?
        "time/plain_map.xr" : assertion_module;
    XrXirLibraryModuleInput bindings[sizeof(forwarder_paths) / sizeof(*forwarder_paths) + catalog_written_limit] = {0};
    char core_namespace[256];
    if (json || stringable) {
        CHECK(module_count <= sizeof(bindings) / sizeof(*bindings));
        const XrXirModule *module = xr_xir_compile_artifact_module(checked);
        /* Older scalar packets precede the dynamic reader dependency. */
        if (parse && module && module->declarations && module->declarations->module_count == module_count - 1)
            --module_count;
        CHECK(module && module->declarations);
        const size_t written = catalog_written_count(module);
        CHECK(module->declarations->module_count == module_count + written);
        CatalogPath merge_paths[7], class_paths[sizeof(cold_encode_paths) / sizeof(*cold_encode_paths)];
        if (class_encode) {
            memcpy(class_paths, cold_encode_paths, sizeof(class_paths));
            class_paths[module_count - 1] = (CatalogPath){"json", "json/public_generic_class_encode_provider.xr"};
            paths = class_paths;
        } else if (json_merge) {
            const CatalogPath *root = generic_merge ? &cold_generic_merge_provider : &cold_merge_provider;
            cold_merge_core_namespace(context, physical, root, core_namespace, sizeof(core_namespace));
            merge_paths[0] = cold_merge_provider;
            merge_paths[1] = (CatalogPath){core_namespace, NULL};
            /* An expectation throws the failure declared by the prelude. */
            merge_paths[2] = (CatalogPath){"prelude", "prelude/builtin_symbols.def"};
            merge_paths[3] = (CatalogPath){"json", "json/types.xr"};
            merge_paths[4] = (CatalogPath){"json", "json/typed-encoding.xr"};
            merge_paths[5] = (CatalogPath){"json", "json/value.xr"};
            merge_paths[6] = cold_generic_merge_provider;
            paths = merge_paths;
        }
        bind_catalog_paths(context, module, paths, module_count, physical, physical, bindings);
        module_count += written;
    } else {
        bindings[0] = (XrXirLibraryModuleInput){{XR_MODULE_IDENTITY_STDLIB, "time", physical}, logical};
    }
    xr_xir_compile_artifact_free(checked);

    XrXirLibraryInput input = {.packet = packet, .length = size, .modules = bindings, .module_count = module_count};
    memcpy(input.sha256, digest, sizeof(input.sha256));
    XrXirLibraryCatalog *catalog = NULL;
    XrCompileResourceStats before = {0};
    if (reject_map) CHECK(xr_compile_resources_stats(context->resources, &before) == XR_COMPILE_RESOURCE_OK);
    status = xr_xir_compile_library_catalog_new_v2(context, &input, 1, &catalog);
    xr_free(digest);
    xr_free(packet);
    if (!execute) {
        if (reject_map) {
            CHECK(status == XR_XIR_BAD_STAGE && !catalog);
            XrCompileResourceStats after = {0};
            CHECK(xr_compile_resources_stats(context->resources, &after) == XR_COMPILE_RESOURCE_OK);
            CHECK(after.held_bytes == before.held_bytes);
        } else CHECK(status == XR_XIR_BAD_STRUCTURE && !catalog);
        xr_compile_resources_free(physical);
        return 0;
    }
    if (status != XR_XIR_OK) fprintf(stderr, "cold catalog: %u\n", (unsigned)status);
    CHECK(status == XR_XIR_OK && catalog);
    size_t count = 0;
    const XrModuleResourceBinding *rows = xr_xir_compile_library_catalog_resources_v2(catalog, &count);
    CHECK(count == module_count && rows);
    for (size_t i = 0; i < count; ++i) {
        CHECK(rows[i].checked && rows[i].authority.kind == bindings[i].authority.kind);
        if (bindings[i].authority.kind == XR_MODULE_IDENTITY_MEMORY) {
            CHECK(!rows[i].logical_path && !rows[i].authority.physical_root);
            CHECK(!strcmp(rows[i].authority.namespace_id, bindings[i].authority.namespace_id));
        } else {
            CHECK(!strcmp(rows[i].logical_path, bindings[i].logical_path));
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
