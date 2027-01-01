/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_tree_facts_types.inc.c - The types of the tree, in the tables of a snapshot
 *
 * KEY CONCEPT:
 *   A type keeps its number. The pool of the tree knows its class, struct and
 *   enum types by definition, and the copy gives each of them its name.
 */
/* The declaration of a definition that names mean, or zero for one that has
 * none. One in a module without text gets its row when something needs it. */
static uint32_t facts_declaration(SourceFacts *f, XrHirDefId definition);

static uint32_t facts_own_parameters(const SourceFacts *f, XrHirDefId definition) {
    return facts_signature(f, definition)->type_parameter_count;
}
/* How many type parameters a declaration sees, with its own. */
static uint32_t facts_seen_parameters(const SourceFacts *f, XrHirDefId definition) {
    uint32_t count = 0;
    for (; definition; definition = facts_def(f, definition)->parent) count += facts_own_parameters(f, definition);
    return count;
}
/* The declaration whose list of type parameters a type at this place counts in. */
static XrHirDefId facts_scope(const SourceFacts *f, XrHirDefId definition) {
    for (; definition; definition = facts_def(f, definition)->parent) {
        const uint32_t kind = facts_def(f, definition)->kind;
        if ((facts_is_callable(kind) || facts_is_type(kind)) && facts_seen_parameters(f, definition)) break;
    }
    return definition;
}
/* A type as the text at `place` means it. */
static XrXirSourceType facts_type(SourceFacts *f, XrHirTypeId type, XrHirDefId place) {
    if (!type) return (XrXirSourceType){0};
    XrXirSourceType made = {.type = xr_hir_type_of(type), .known = true};
    if (xr_xir_type_span(f->view->pool, made.type)) {
        made.generic_owner = facts_declaration(f, facts_scope(f, place));
        made.known = made.generic_owner != 0;
    }
    return made;
}

static XrXirLiteral facts_literal(const SourceFacts *f, XrHirTextId text) {
    return (XrXirLiteral){facts_text(f, text), facts_text_length(f, text)};
}
static XrXirLiteral facts_module_name(const SourceFacts *f, uint32_t module) {
    const char *identity = module < f->modules.count ? FACT_AT(f, modules, XrXirSourceQueryModule, module + 1)->identity : NULL;
    return (XrXirLiteral){identity, identity ? (uint32_t)strlen(identity) : 0};
}

static XrXirType *facts_arguments(SourceFacts *f, const XrHirTypeSyntax *written) {
    XrXirType *types = facts_take(f, written->count, sizeof(*types));
    for (uint32_t i = 0; types && i < written->count; ++i) {
        const XrHirSyntaxId argument = f->view->links[written->first + i];
        const XrHirTypeId type = argument ? f->view->types[argument - 1].type : 0;
        if (!type) return NULL;
        types[i] = xr_hir_type_of(type);
    }
    return types;
}

/* What a type parameter asks for. A name that means nothing asks for nothing. */
static XrXirConstraint facts_constraint(SourceFacts *f, XrHirDefId parameter) {
    XrXirConstraint made = {0};
    const XrHirSyntaxId list = facts_def(f, parameter)->type;
    const XrHirTypeSyntax *bounds = list ? &f->view->types[list - 1] : NULL;
    XrXirInterfaceApplication *interfaces = bounds ? facts_take(f, bounds->count, sizeof(*interfaces)) : NULL;
    for (uint32_t i = 0; interfaces && i < bounds->count; ++i) {
        const XrHirSyntaxId bound = f->view->links[bounds->first + i];
        const XrHirTypeSyntax *written = bound ? &f->view->types[bound - 1] : NULL;
        const XrHirDefId target = written ? facts_subject(f, written->target) : 0;
        if (!target) continue;
        if (facts_def(f, target)->module == UINT32_MAX) {
            made.markers |= xr_xir_constraint_marker(facts_text(f, written->name));
        } else if (f->interfaces[target]) {
            const XrXirType *arguments = facts_arguments(f, written);
            if (!written->count || arguments)
                interfaces[made.interface_count++] =
                    (XrXirInterfaceApplication){f->interfaces[target] - 1, arguments, written->count};
        }
    }
    made.interfaces = made.interface_count ? interfaces : NULL;
    return made;
}

static void facts_interfaces(SourceFacts *f, XrXirTypes *types) {
    uint32_t count = 0;
    for (XrHirDefId d = 1; d <= f->view->definition_count; ++d)
        if (facts_def(f, d)->kind == XR_HIR_DEF_INTERFACE) f->interfaces[d] = ++count;
    XrXirInterfaceTable *table = facts_take(f, count ? 1 : 0, sizeof(*table));
    XrXirInterfaceDeclaration *rows = facts_take(f, count, sizeof(*rows));
    if (!table || !rows) return;
    for (XrHirDefId d = 1; d <= f->view->definition_count; ++d) {
        const XrHirDefinition *row = facts_def(f, d);
        if (f->interfaces[d])
            rows[f->interfaces[d] - 1] = (XrXirInterfaceDeclaration){.module = facts_module_name(f, row->module),
                .name = facts_literal(f, row->name), .exported = !!(row->flags & XR_HIR_DEF_EXPORTED),
                .parameter_count = facts_own_parameters(f, d)};
    }
    *table = (XrXirInterfaceTable){rows, count};
    types->interfaces = table;
}

static void facts_nominals(SourceFacts *f, XrXirTypes *types) {
    const XrXirNominalTable *known = f->view->pool->nominals;
    const uint32_t count = known ? known->count : 0;
    XrXirNominalTable *table = facts_take(f, count ? 1 : 0, sizeof(*table));
    XrXirNominalDeclaration *rows = facts_take(f, count, sizeof(*rows));
    if (!table || !rows) return;
    for (uint32_t n = 0; n < count; ++n) {
        const XrHirDefinition *row = facts_def(f, f->view->nominals[n]);
        rows[n] = (XrXirNominalDeclaration){.module = facts_module_name(f, row->module),
            .name = facts_literal(f, row->name), .exported = !!(row->flags & XR_HIR_DEF_EXPORTED),
            .parameter_count = known->declarations[n].parameter_count, .kind = known->declarations[n].kind,
            .flags = (row->kind == XR_HIR_DEF_CLASS && row->flags & XR_HIR_DEF_OPEN ? XR_XIR_NOMINAL_OPEN : 0u) |
                (row->kind != XR_HIR_DEF_CLASS && row->flags & XR_HIR_DEF_MOVE_ONLY ? XR_XIR_NOMINAL_MOVE_ONLY : 0u)};
    }
    *table = (XrXirNominalTable){.declarations = rows, .count = count};
    types->nominals = table;
}

static const void *facts_copy(SourceFacts *f, const void *rows, uint32_t count, size_t size) {
    void *copy = facts_take(f, rows ? count : 0, size);
    if (copy) memcpy(copy, rows, count * size);
    return copy;
}
static void facts_types(SourceFacts *f) {
    const XrXirTypes *pool = f->view->pool;
    XrXirTypes *types = facts_take(f, 1, sizeof(*types));
    XrXirTypeNode *nodes = xr_xir_source_snapshot_allocate(f->snapshot, pool->count, sizeof(*nodes), &f->status);
    for (uint32_t i = 0; nodes && i < pool->count && facts_ok(f); ++i) {
        nodes[i] = pool->nodes[i];
        nodes[i].parameters = facts_copy(f, nodes[i].parameters, xr_xir_type_parameter_slots(&nodes[i]), sizeof(*nodes[i].parameters));
        nodes[i].nominal.arguments = facts_copy(f, nodes[i].nominal.arguments, nodes[i].nominal.argument_count,
            sizeof(*nodes[i].nominal.arguments));
        nodes[i].nominal.fields = facts_copy(f, nodes[i].nominal.fields, nodes[i].nominal.field_count,
            sizeof(*nodes[i].nominal.fields));
    }
    if (!facts_ok(f)) return;
    types->nodes = nodes;
    types->count = pool->count;
    facts_nominals(f, types);
    facts_interfaces(f, types);
    f->snapshot->view.types = types;
}
