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

/* A module of a package keeps the dependencies it was checked with. What the
 * compiler writes for a type of that module is a module with its own. */
static bool source_library_use(SourceContext *ctx, uint32_t module, uint32_t target, const char *failure) {
    if (module == target || ctx->graph->specs[module].representation == XR_MODULE_CHECKED_LIBRARY) return true;
    const XrModuleStatus status = xr_compile_module_graph_add_dependency(ctx->graph, (int)module, (int)target);
    return status == XR_MODULE_OK || source_module_fail(ctx, NULL, status, failure);
}

/* ---- Files of the library ---- */

/* A file that holds the members of a built-in type, or other functions that
 * the compiler calls for the program. */
static uint32_t source_library_file(SourceContext *ctx, uint32_t module, const char *logical) {
    char space[16] = {0};
    const char *end = strchr(logical, '/');
    XR_DCHECK(end && (size_t)(end - logical) < sizeof(space), "a library file is in a directory");
    memcpy(space, logical, (size_t)(end - logical));
    const XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_STDLIB, space, NULL};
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
    if (ok && source_text_same(ctx, NULL, logical, XIR_REGEX_LOGICAL)) ctx->regex_module = (uint32_t)index + 1;
    return ok && source_library_use(ctx, module, (uint32_t)index, "library file cannot be used here") ?
        (uint32_t)index + 1 : 0;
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

static bool source_json_types_use(SourceContext *ctx, uint32_t index) {
    if (ctx->json_types_module) return true;
    const XrModuleSpec *spec = &ctx->graph->specs[index];
    if (spec->representation != XR_MODULE_CHECKED_HISTORY && (spec->authority.kind != XR_MODULE_IDENTITY_STDLIB ||
            !source_text_same(ctx, NULL, spec->authority.namespace_id, "json") ||
            !source_text_same(ctx, NULL, spec->logical_path, xir_json_types_logical)))
        return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "JSON types have foreign authority");
    ctx->json_types_module = index + 1;
    return source_json_types_governed(ctx, index);
}

/* Whether an earlier generation of an interactive program declares the name
 * JSON. Relocation comes later, so consult only the authenticated names. */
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
    if (!source_json_nominal_name(ctx, name)) return 0;
    const uint32_t types = source_library_file(ctx, module, xir_json_types_logical);
    return types && source_json_types_use(ctx, types - 1) ? types : 0;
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

/* ---- What the program tree asks ---- */

static bool source_prelude_declares(SourceContext *ctx, const char *name) {
    if (source_prelude_written_name(ctx, NULL, name) || source_text_same(ctx, NULL, name, "Stringable")) return true;
    for (uint32_t e = 0; e < xir_prelude_source.enum_count; ++e)
        if (source_text_same(ctx, NULL, name, xir_prelude_source.enums[e].name)) return true;
    return false;
}

/* The declaration that a name of the regular expression types means. The program tree brought the file in
 * when it met the name. */
static SourceName *source_regex_name(SourceContext *ctx, const char *name) {
    if (!ctx->regex_module || !xir_regex_declares(NULL, name)) return NULL;
    return find_name(ctx, ctx->names[ctx->regex_module - 1], name);
}

static uint32_t source_language_name(SourceContext *ctx, uint32_t module, const char *name) {
    if (source_prelude_declares(ctx, name)) return source_prelude_use(ctx, module);
    if (xir_prelude_function(name))
        return ctx->prelude_functions = source_library_file(ctx, module, xir_prelude_functions_file);
    char logical[64], canonical[160];
    int index = -1;
    if (source_text_same(ctx, NULL, name, "Path")) return source_path_load(ctx, &index) ? (uint32_t)index + 1 : 0;
    if (xir_regex_declares(NULL, name)) return source_library_file(ctx, module, XIR_REGEX_LOGICAL);
    /* The others need the import that brings their module in. */
    return xir_library_coordinates(xir_prelude_declaration_module(name), logical, canonical) &&
        source_library_find(ctx, canonical, "library declaration owner is ambiguous", &index) ? (uint32_t)(index + 1) : 0;
}

static uint32_t source_tree_library(void *pointer, uint32_t module, const char *space, const char *name,
    const XrHirTreeModule **modules, uint32_t *count) {
    SourceContext *ctx = pointer;
    if (ctx->diagnostic.status != XR_XIR_OK || ctx->core_factory) return 0;
    if (space && (source_text_same(ctx, NULL, space, "JSON") || !strncmp(space, "json/", 5)) &&
        source_json_history_shadow(ctx, module)) return 0;
    const uint32_t outer = ctx->module;
    ctx->module = module;
    const uint32_t found = !space ? source_language_name(ctx, module, name) :
        strchr(space, '/') ? source_library_file(ctx, module, space) :
        source_text_same(ctx, NULL, space, "JSON") ? source_json_name(ctx, module, name) :
        xir_regex_declares(space, name) ? source_library_file(ctx, module, XIR_REGEX_LOGICAL) : 0;
    if (!source_tree_modules(ctx, modules, count)) return 0;
    ctx->module = outer;
    return found;
}

static uint32_t source_tree_write(void *pointer, uint32_t reader, const char *text, const uint32_t *targets, uint32_t target_count,
    const XrHirTreeModule **modules, uint32_t *count) {
    SourceContext *ctx = pointer;
    if (ctx->diagnostic.status != XR_XIR_OK) return 0;
    const XrModuleWritten written = {text, (const int *)targets, (int)target_count};
    char *error = NULL;
    int index = -1;
    const XrModuleStatus status = xr_compile_module_graph_include_written(ctx->graph, &written, &index, &error);
    if (status != XR_MODULE_OK)
        source_module_fail(ctx, NULL, status, error ? error : "a function that the compiler wrote does not parse");
    xr_compile_resources_free(error);
    return status == XR_MODULE_OK && (!reader || source_library_use(ctx, reader - 1, (uint32_t)index,
        "a module that the compiler wrote cannot be used here")) && source_tree_modules(ctx, modules, count) ?
        (uint32_t)index + 1 : 0;
}

/* Library modules that the program has before anything asks for them. */
static bool source_library_present(SourceContext *ctx) {
    const int count = ctx->graph->spec_count;
    for (int i = 0; i < count; ++i) {
        if (source_text_same(ctx, NULL, ctx->graph->specs[i].canonical, xir_json_types_canonical) &&
            !source_json_types_use(ctx, (uint32_t)i)) return false;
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
