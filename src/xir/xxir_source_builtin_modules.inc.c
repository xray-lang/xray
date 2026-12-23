/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_builtin_modules.inc.c - Bring in the modules behind names nobody imports
 *
 * KEY CONCEPT:
 *   The program tree asks for a module when a name or a type of the program
 *   resolves to something that module declares. A name that the program hides
 *   with one of its own never gets here. The module that asks depends on the
 *   one it gets; ordinary lookup and declaration proof then grant authority.
 */
typedef struct SourceJsonOwner {
    unsigned flag;
    const char *logical;
    size_t module; /* place of its number in the context */
} SourceJsonOwner;
enum { SOURCE_JSON_PARSE_OWNER, SOURCE_JSON_REST_OWNER, SOURCE_JSON_TYPES_OWNER, SOURCE_JSON_DYNAMIC_OWNER };
static const SourceJsonOwner source_json_owners[] = {
    [SOURCE_JSON_PARSE_OWNER] = {SOURCE_JSON_PARSE, XR_XIR_JSON_PARSE_DOCUMENT, offsetof(SourceContext, json_parse_module)},
    [SOURCE_JSON_REST_OWNER] = {SOURCE_JSON_REST, XR_XIR_JSON_REST_DOCUMENT, offsetof(SourceContext, json_rest_module)},
    [SOURCE_JSON_TYPES_OWNER] = {SOURCE_JSON_TYPES, xir_json_types_logical, offsetof(SourceContext, json_types_module)},
    [SOURCE_JSON_DYNAMIC_OWNER] = {SOURCE_JSON_DYNAMIC, "json/dynamic-document.xr", offsetof(SourceContext, json_dynamic_module)},
    {SOURCE_JSON_ENCODE, "json/dynamic-encoding.xr", offsetof(SourceContext, json_encode_module)},
    {SOURCE_JSON_REQUIRE, "json/path-require.xr", offsetof(SourceContext, json_require_module)},
    {SOURCE_JSON_EDIT, "json/path-editing.xr", offsetof(SourceContext, json_edit_module)},
    {SOURCE_JSON_MERGE, "json/merge-rest.xr", offsetof(SourceContext, json_merge_module)},
    {SOURCE_JSON_SYNTAX, "json/syntax.xr", offsetof(SourceContext, json_syntax_module)},
    {SOURCE_JSON_INSPECTION, "json/inspection.xr", offsetof(SourceContext, json_inspection_module)},
};
enum { SOURCE_JSON_OWNER_COUNT = sizeof(source_json_owners) / sizeof(*source_json_owners) };

static unsigned source_json_member_owners(SourceContext *ctx, const char *name) {
    static const struct { const char *name; unsigned owners; } members[] = {
        {"isValid", SOURCE_JSON_SYNTAX}, {"parse", SOURCE_JSON_PARSE | SOURCE_JSON_TYPES},
        {"decode", SOURCE_JSON_TYPES}, {"decodeObject", SOURCE_JSON_TYPES},
        {"containsPath", SOURCE_JSON_DYNAMIC | SOURCE_JSON_TYPES}, {"get", SOURCE_JSON_DYNAMIC | SOURCE_JSON_TYPES},
        {"require", SOURCE_JSON_REQUIRE | SOURCE_JSON_DYNAMIC | SOURCE_JSON_TYPES},
        {"set", SOURCE_JSON_EDIT | SOURCE_JSON_TYPES}, {"remove", SOURCE_JSON_EDIT | SOURCE_JSON_TYPES},
        {"parseWithRest", SOURCE_JSON_REST | SOURCE_JSON_PARSE | SOURCE_JSON_DYNAMIC | SOURCE_JSON_TYPES},
        {"merge", SOURCE_JSON_MERGE | SOURCE_JSON_TYPES}, {"stringify", SOURCE_JSON_ENCODE | SOURCE_JSON_TYPES},
    };
    for (size_t i = 0; i < sizeof(members) / sizeof(*members); ++i)
        if (source_text_same(ctx, NULL, name, members[i].name)) return members[i].owners;
    if (source_json_dynamic_declaration(ctx, name)) return SOURCE_JSON_DYNAMIC | SOURCE_JSON_TYPES;
    if (source_json_inspector(ctx, name)) return SOURCE_JSON_INSPECTION;
    return source_json_nominal_name(ctx, name) ? SOURCE_JSON_TYPES : 0;
}

static uint32_t *source_json_owner_module(SourceContext *ctx, const SourceJsonOwner *owner) {
    return (uint32_t *)(void *)((char *)ctx + owner->module);
}

/* Checked history has durable declaration identities outside the resolver's
 * file index, so an owner that is there is found by its name. */
static bool source_library_find(SourceContext *ctx, const char *canonical, const char *ambiguous, int *index) {
    for (int i = 0; i < ctx->graph->spec_count; ++i) {
        if (!source_request_poll(ctx, NULL)) return false;
        if (!source_text_same(ctx, NULL, ctx->graph->specs[i].canonical, canonical)) continue;
        if (*index >= 0) return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, ambiguous);
        *index = i;
    }
    return ctx->diagnostic.status == XR_XIR_OK;
}

static bool source_library_use(SourceContext *ctx, uint32_t module, uint32_t target, const char *failure) {
    if (module == target) return true;
    const XrModuleStatus status = xr_compile_module_graph_add_dependency(ctx->graph, (int)module, (int)target);
    return status == XR_MODULE_OK || source_module_fail(ctx, NULL, status, failure);
}

/* ---- JSON ---- */

/* The enum declarations have one governed text. Borrowed syntax has none; the
 * program tree tells what it says. */
static bool source_json_types_governed(SourceContext *ctx, uint32_t module) {
    const XrModuleSpec *spec = &ctx->graph->specs[module];
    if (source_owned_checked(spec)) {
        const XrXirModule *owned = source_owned_module_view(ctx, module);
        if (!owned) return false;
        const uint32_t ordinal = spec->representation == XR_MODULE_CHECKED_HISTORY ?
            spec->history_module : spec->resource->checked_module;
        const XrXirStatus checked = library_json_types_validate(owned, ordinal, ctx->request);
        return checked == XR_XIR_OK || source_fail(ctx, NULL, checked, "invalid checked JSON type owner");
    }
    if (spec->ast_borrowed ? !ctx->tree || source_json_types_syntax(ctx, module) :
            source_text_same(ctx, NULL, spec->source_text, xir_json_types_source)) return true;
    return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "JSON types differ from the governed source");
}

static bool source_json_include(SourceContext *ctx, const SourceJsonOwner *owner, const char *canonical, int *index) {
    const XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_STDLIB, "json", NULL};
    XrModuleStatus status = xr_compile_module_graph_include_catalog_logical(ctx->graph, &authority, owner->logical, index);
    if (status != XR_MODULE_OK) return source_module_fail(ctx, NULL, status, "JSON namespace owner lookup failed");
    if (*index >= 0) return true;
    char *error = NULL;
    status = xr_compile_module_graph_include_stdlib_source(ctx->graph, authority.namespace_id, owner->logical, &error);
    if (status != XR_MODULE_OK) source_module_fail(ctx, NULL, status, error ? error : "JSON namespace source discovery failed");
    xr_compile_resources_free(error);
    if (status != XR_MODULE_OK) return false;
    status = xr_compile_module_graph_find(ctx->graph, canonical, index);
    return (status == XR_MODULE_OK && *index >= 0) ||
        source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "JSON namespace owner is missing");
}

static bool source_json_load(SourceContext *ctx, const SourceJsonOwner *owner) {
    uint32_t *module = source_json_owner_module(ctx, owner);
    if (*module) return true;
    const XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_STDLIB, "json", NULL};
    char *canonical = NULL;
    const XrModuleStatus status = xr_compile_module_identity_from_logical(ctx->compile.resources, &authority,
        owner->logical, &canonical);
    if (status != XR_MODULE_OK) return source_module_fail(ctx, NULL, status, "JSON declaration identity failed");
    int index = -1;
    const bool ok = source_library_find(ctx, canonical, "JSON namespace owner is ambiguous", &index) &&
        (index >= 0 || source_json_include(ctx, owner, canonical, &index));
    xr_compile_resources_free(canonical);
    if (!ok) return false;
    const XrModuleSpec *spec = &ctx->graph->specs[index];
    if (spec->representation != XR_MODULE_CHECKED_HISTORY && (spec->authority.kind != XR_MODULE_IDENTITY_STDLIB ||
            !source_text_same(ctx, NULL, spec->authority.namespace_id, "json") ||
            !source_text_same(ctx, NULL, spec->logical_path, owner->logical)))
        return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "JSON namespace owner has foreign authority");
    *module = (uint32_t)index + 1;
    if (owner->flag == SOURCE_JSON_TYPES) return source_json_types_governed(ctx, (uint32_t)index);
    /* Source scalar readers import the dynamic document reader for generic
     * Value and Object. Older Checked packets own their closure. */
    return owner->flag != SOURCE_JSON_PARSE || source_owned_checked(spec) ||
        source_json_load(ctx, &source_json_owners[SOURCE_JSON_DYNAMIC_OWNER]);
}

/* Relocation comes later, so consult only the authenticated visible names.
 * Resolving a name here would create a dependency before normal semantic lookup. */
static bool source_json_history_shadow(SourceContext *ctx, uint32_t module) {
    if (!ctx->history || module != (uint32_t)ctx->graph->entry_index) return false;
    const SourceSemanticEnvironment *previous = ctx->history->unit->semantic;
    for (uint32_t i = 0; i < previous->latest_count; ++i) {
        if (!source_request_poll(ctx, NULL)) return false;
        const SourceName *binding = previous->latest[i];
        if (binding && source_text_same(ctx, NULL, binding->name, "JSON")) return true;
    }
    return false;
}

static uint32_t source_json_name(SourceContext *ctx, uint32_t module, const char *name) {
    const unsigned owners = source_json_member_owners(ctx, name);
    if (!owners || source_json_history_shadow(ctx, module)) return 0;
    for (size_t i = 0; i < SOURCE_JSON_OWNER_COUNT; ++i) {
        const SourceJsonOwner *owner = &source_json_owners[i];
        if (owners & owner->flag && (!source_json_load(ctx, owner) || !source_library_use(ctx, module,
                *source_json_owner_module(ctx, owner) - 1, "JSON namespace dependency failed"))) return 0;
    }
    return source_json_nominal_name(ctx, name) ? ctx->json_types_module : 0;
}

/* ---- The prelude ---- */

static bool source_prelude_load(SourceContext *ctx) {
    if (ctx->prelude_module) return true;
    const XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_STDLIB, "prelude", NULL};
    int index = -1;
    if (!source_library_find(ctx, XIR_PRELUDE_CANONICAL, "governed Checked prelude is not unique", &index)) return false;
    XrModuleStatus status = index < 0 ?
        xr_compile_module_graph_include_catalog_logical(ctx->graph, &authority, XIR_PRELUDE_LOGICAL, &index) : XR_MODULE_OK;
    if (status != XR_MODULE_OK) return source_module_fail(ctx, NULL, status, "canonical prelude Catalog selection failed");
    if (index < 0) {
        char *error = NULL;
        status = xr_compile_module_graph_include_logical_source(ctx->graph, &authority, XIR_PRELUDE_LOGICAL,
            NULL, xir_prelude_source.text, &error);
        if (status != XR_MODULE_OK) source_module_fail(ctx, NULL, status, error ? error : "canonical prelude Source discovery failed");
        xr_compile_resources_free(error);
        if (status != XR_MODULE_OK) return false;
        status = xr_compile_module_graph_find(ctx->graph, XIR_PRELUDE_CANONICAL, &index);
    }
    if (status != XR_MODULE_OK || index < 0)
        return source_module_fail(ctx, NULL, status == XR_MODULE_OK ? XR_MODULE_INVALID : status, "canonical prelude identity is missing");
    const XrModuleSpec *selected = &ctx->graph->specs[index];
    if (source_owned_checked(selected)) {
        const XrXirModule *owner = source_owned_module_view(ctx, (uint32_t)index);
        if (!owner) return false;
        const uint32_t ordinal = selected->representation == XR_MODULE_CHECKED_HISTORY ?
            selected->history_module : selected->resource->checked_module;
        bool admitted = false;
        const XrXirStatus checked = library_prelude_module(owner, ordinal, &admitted, ctx->request);
        if (checked != XR_XIR_OK || !admitted)
            return source_fail(ctx, NULL, checked == XR_XIR_OK ? XR_XIR_BAD_STRUCTURE : checked,
                "governed Checked prelude inventory is invalid");
    }
    ctx->prelude_module = (uint32_t)index + 1;
    return true;
}

static uint32_t source_prelude_use(SourceContext *ctx, uint32_t module) {
    return source_prelude_load(ctx) && source_library_use(ctx, module, ctx->prelude_module - 1,
        "canonical prelude dependency failed") ? ctx->prelude_module : 0;
}

/* A checked module has no names to resolve. What it hands out can need the
 * prelude that it already owns. */
static bool source_prelude_checked(SourceContext *ctx) {
    for (int m = 0; m < ctx->graph->spec_count && !ctx->prelude_module; ++m) {
        const XrModuleSpec *spec = &ctx->graph->specs[m];
        if (source_owned_checked(spec) && source_text_same(ctx, NULL, spec->canonical, XIR_PRELUDE_CANONICAL) &&
            !source_prelude_load(ctx)) return false;
        if (ctx->diagnostic.status != XR_XIR_OK) return false;
    }
    return true;
}

/* A value can have a type of the prelude in a module that never names one. */
static bool source_prelude_values(SourceContext *ctx) {
    const XrHirTreeView *view = &ctx->tree->view;
    const uint32_t count = ctx->prelude_module && view->pool ? view->pool->count : 0;
    bool *mentions = count ? source_alloc(ctx, count, sizeof(*mentions)) : NULL;
    if (!mentions) return ctx->diagnostic.status == XR_XIR_OK;
    bool any = false;
    for (uint32_t i = 0; i < count; ++i) {
        const XrXirTypeNode *node = &view->pool->nodes[i];
#define MENTIONS(type) ((uint32_t)(type) - XR_XIR_CONSTRUCTED_TYPE_BASE < i && \
    mentions[(uint32_t)(type) - XR_XIR_CONSTRUCTED_TYPE_BASE])
        bool found = MENTIONS(node->element) || MENTIONS(node->result);
        for (uint32_t p = 0; p < xr_xir_type_parameter_slots(node) && !found; ++p) found = MENTIONS(node->parameters[p].type);
        for (uint32_t a = 0; a < node->nominal.argument_count && !found; ++a) found = MENTIONS(node->nominal.arguments[a]);
#undef MENTIONS
        const XrHirDefId named = node->kind == XR_XIR_TYPE_NOMINAL ? view->nominals[node->nominal.declaration] : 0;
        mentions[i] = found || (named && view->definitions[named - 1].module == ctx->prelude_module - 1);
        any |= mentions[i];
    }
    for (uint32_t m = 0; any && m < view->module_count; ++m) {
        const XrHirModule *module = &view->modules[m];
        for (uint32_t n = 0; n < module->node_count; ++n) {
            const uint32_t type = (uint32_t)xr_hir_type_of(view->nodes[module->first_node - 1 + n].type) - XR_XIR_CONSTRUCTED_TYPE_BASE;
            if (type >= count || !mentions[type]) continue;
            if (!source_prelude_use(ctx, m)) return false;
            break;
        }
    }
    return source_request_poll(ctx, NULL);
}

/* ---- Files of the library ---- */

/* A file that holds the members of a built-in type, or other functions that
 * the compiler calls for the program. */
static uint32_t source_library_file(SourceContext *ctx, uint32_t module, const char *logical) {
    const XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_STDLIB, "prelude", NULL};
    char *canonical = NULL, *error = NULL;
    int index = -1;
    XrModuleStatus status = xr_compile_module_identity_from_logical(ctx->compile.resources, &authority,
        logical, &canonical);
    bool ok = status == XR_MODULE_OK &&
        source_library_find(ctx, canonical, "library file is ambiguous", &index);
    if (ok && index < 0) {
        status = xr_compile_module_graph_include_catalog_logical(ctx->graph, &authority, logical, &index);
        if (status == XR_MODULE_OK && index < 0)
            status = xr_compile_module_graph_include_stdlib_source(ctx->graph, authority.namespace_id, logical, &error);
        if (status == XR_MODULE_OK && index < 0) status = xr_compile_module_graph_find(ctx->graph, canonical, &index);
    }
    if (status != XR_MODULE_OK || (ok && index < 0))
        ok = source_module_fail(ctx, NULL, status == XR_MODULE_OK ? XR_MODULE_INVALID : status,
            error ? error : "library file is missing");
    xr_compile_resources_free(error);
    xr_compile_resources_free(canonical);
    return ok && source_library_use(ctx, module, (uint32_t)index, "library file cannot be used here") ?
        (uint32_t)index + 1 : 0;
}

/* ---- What the program tree asks ---- */

static bool source_prelude_declares(SourceContext *ctx, const char *name) {
    if (source_prelude_class_name(ctx, NULL, name) || source_text_same(ctx, NULL, name, "Stringable")) return true;
    for (uint32_t e = 0; e < xir_prelude_source.enum_count; ++e)
        if (source_text_same(ctx, NULL, name, xir_prelude_source.enums[e].name)) return true;
    return false;
}

static uint32_t source_language_name(SourceContext *ctx, uint32_t module, const char *name) {
    if (source_prelude_declares(ctx, name)) return source_prelude_use(ctx, module);
    char logical[64], canonical[160];
    int index = -1;
    if (source_text_same(ctx, NULL, name, "Path")) return source_path_load(ctx, &index) ? (uint32_t)index + 1 : 0;
    /* The others need the import that brings their module in. */
    return xir_library_coordinates(xir_prelude_declaration_module(name), logical, canonical) &&
        source_library_find(ctx, canonical, "library declaration owner is ambiguous", &index) ? (uint32_t)(index + 1) : 0;
}

static uint32_t source_tree_library(void *pointer, uint32_t module, const char *space, const char *name,
    const XrHirTreeModule **modules, uint32_t *count) {
    SourceContext *ctx = pointer;
    if (ctx->diagnostic.status != XR_XIR_OK || ctx->core_factory) return 0;
    const uint32_t outer = ctx->module;
    ctx->module = module;
    const XrNativeTypeDeclaration *native = space ? xr_native_declaration_by_name(space) : NULL;
    const uint32_t found = !space ? source_language_name(ctx, module, name) :
        strchr(space, '/') ? source_library_file(ctx, module, space) :
        native && native->library ? source_library_file(ctx, module, native->library) :
        source_text_same(ctx, NULL, space, "JSON") ? source_json_name(ctx, module, name) : 0;
    if (!source_tree_modules(ctx, modules, count)) return 0;
    ctx->module = outer;
    return found;
}

static bool source_tree_write(void *pointer, const char *text, const uint32_t *targets, uint32_t target_count,
    const XrHirTreeModule **modules, uint32_t *count) {
    SourceContext *ctx = pointer;
    if (ctx->diagnostic.status != XR_XIR_OK) return false;
    const XrModuleWritten written = {text, (const int *)targets, (int)target_count};
    char *error = NULL;
    int index = -1;
    const XrModuleStatus status = xr_compile_module_graph_include_written(ctx->graph, &written, &index, &error);
    if (status != XR_MODULE_OK)
        source_module_fail(ctx, NULL, status, error ? error : "a function that the compiler wrote does not parse");
    xr_compile_resources_free(error);
    return status == XR_MODULE_OK && source_tree_modules(ctx, modules, count);
}

/* Library modules that the program has before anything asks for them. */
static bool source_library_present(SourceContext *ctx) {
    const SourceJsonOwner *const parse = &source_json_owners[SOURCE_JSON_PARSE_OWNER];
    const SourceJsonOwner *const rest = &source_json_owners[SOURCE_JSON_REST_OWNER];
    const SourceJsonOwner *const types = &source_json_owners[SOURCE_JSON_TYPES_OWNER];
    const int count = ctx->graph->spec_count;
    for (int i = 0; i < count; ++i) {
        const char *canonical = ctx->graph->specs[i].canonical;
        const bool parses = source_text_same(ctx, NULL, canonical, "stdlib-module-v1:module=4:json:path=32:" XR_XIR_JSON_PARSE_DOCUMENT);
        const bool rests = source_text_same(ctx, NULL, canonical, "stdlib-module-v1:module=4:json:path=24:" XR_XIR_JSON_REST_DOCUMENT);
        if ((parses && !source_json_load(ctx, parse)) || (rests && !source_json_load(ctx, rest)) ||
            ((parses || source_text_same(ctx, NULL, canonical, xir_json_types_canonical)) && !source_json_load(ctx, types)))
            return false;
        if (ctx->diagnostic.status != XR_XIR_OK) return false;
    }
    return true;
}

/* Complete the module graph and build the program tree over it. */
static bool source_library_open(SourceContext *ctx) {
    if (!source_library_present(ctx) || !source_tree_open(ctx) || !source_prelude_checked(ctx) ||
        !source_prelude_values(ctx)) return false;
    const uint32_t types = ctx->json_types_module;
    return !types || !ctx->graph->specs[types - 1].ast_borrowed || source_json_types_governed(ctx, types - 1);
}
